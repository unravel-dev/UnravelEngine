#pragma once

#include <engine/ecs/ecs.h>
#include <engine/layers/layer_mask.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/model.h>
#include <engine/rendering/batch_collector.h>
#include <engine/rendering/feature_limits.h>
#include <engine/rendering/light.h>
#include <engine/rendering/material_graph/graph_material_programs.h>
#include <engine/rendering/render_feature_support.h>
#include <engine/rendering/particles/ps/particle_types.h>
#include <graphics/frame_buffer.h>
#include <graphics/render_view.h>
#include <hpp/optional.hpp>
#include <math/color.h>
#include <spatial/box_index.h>

#include <cstdint>
#include <functional>
#include <vector>


#include "passes/assao_pass.h"
#include "passes/gtao_pass.h"
#include "passes/atmospheric_pass_perez.h"
#include "passes/atmospheric_pass_skybox.h"
#include "passes/auto_exposure_pass.h"
#include "passes/blit_pass.h"
#include "passes/depth_copy_pass.h"
#include "passes/decal_pass.h"
#include "passes/post_material_pass.h"
#include "passes/mask_pass.h"
#include "volume_resolver.h"
#include "passes/fog_pass.h"
#include "passes/fxaa_pass.h"
#include "passes/hiz_pass.h"
#include "passes/particle_half_res_pass.h"
#include "passes/prefilter_pass.h"
#include "passes/ssr_pass.h"
#include "passes/gi_clipmap_compose_pass.h"
#include "passes/temporal_probe_pass.h"
#include "passes/gi_gather_pass.h"
#include "passes/gi_reflection_pass.h"
#include "passes/gi_surface_cache_pass.h"
#include "passes/gi_visualize_pass.h"
#include "passes/gpu_frame_counts.h"
#include "passes/scene_history_pass.h"
#include "passes/ssil_pass.h"
#include "passes/bloom_pass.h"
#include "passes/tonemapping_pass.h"
#include "passes/upscale_pass.h"
#include "passes/coverage_alpha_pass.h"
#include "passes/taa_pass.h"
#include "culling_view.h"
#include "lit_image.h"
#include "pre_exposure.h"
#include "volume_resolver.h"

#include <engine/ui/ecs/components/ui_document_component.h>
#include <engine/rendering/clusters/cluster_stats.h>
#include <engine/rendering/ecs/components/text_component.h>
#include <engine/ecs/components/transform_component.h>

#include <base/basetypes.hpp>
#include <context/context.hpp>

#include <hpp/small_vector.hpp>
#include <map>
#include <memory>
#include <vector>


namespace unravel
{
namespace ps_soa
{
struct render_batch;
struct material_draw;
} // namespace ps_soa
class gi_radiance_cache;
class light_component;
class particle_emitter_component;
struct model_cull_record;
class model_render_records;
namespace shadow
{
class shadow_resources;
class shadowmap_generator;
} // namespace shadow

namespace rendering
{
/// A model in a view.
struct visibility_data
{
    entt::handle entity;
    /// Its slot in the scene's model_render_records.
    uint32_t slot;
    unravel::lod_data lod_data;
};

using visibility_set_models_t = hpp::small_vector<visibility_data>;

struct pipeline_stats
{
    /// Frames request_view_counts keeps the views counting for: enough for a statistics view that asks once a frame.
    static constexpr uint32_t view_count_frames = 3;
    /// Asks the views of the next @p frames for the counts that cost them time to make: the models and shadow casters their
    /// culling kept and turned down. What shows statistics calls it every frame it shows them; the views make none otherwise.
    static void request_view_counts(uint32_t frames = view_count_frames);
    /// Whether the views of this frame make those counts.
    static auto are_view_counts_requested() -> bool;

    uint32_t drawn_models = 0;
    uint32_t drawn_static_submeshes = 0;
    uint32_t drawn_skinned_models = 0;
    uint32_t drawn_skinned_submeshes = 0;
    uint32_t drawn_submeshes_for_shadows = 0;
    uint32_t drawn_skinned_submeshes_for_shadows = 0;

    /// The scene's models with something to draw, whichever pass draws them: those with a submesh in the camera's view,
    /// and those culling turned down (out of the view, or too small in it). Then their submeshes, each once at the level
    /// of detail in use. Counted on request (request_view_counts), for a camera's own view alone: not for the faces of
    /// the reflection probes its run captures.
    uint32_t visible_models = 0;
    uint32_t culled_models = 0;
    uint32_t visible_submeshes = 0;
    uint32_t culled_submeshes = 0;
    /// The models that cast shadows, once for each light whose shadow maps a view brought up to date: those drawn into
    /// its maps this frame. Then, counted on request (request_view_counts), those culling turned down. The ones a reused
    /// map shows are neither: nothing draws them this frame.
    uint32_t drawn_shadow_casters = 0;
    uint32_t culled_shadow_casters = 0;

    uint32_t drawn_lights = 0;
    /// Lights that shine and that a view left out: they reach nothing in it, are past their Max Draw Distance, or past
    /// the view's budget of particle lights.
    uint32_t culled_lights = 0;
    uint32_t drawn_lights_casting_shadows = 0;
    /// Shadow maps rendered and reused this frame (shadow map caching): a spot or point light's map counts once, each
    /// cascade of the sun once.
    uint32_t shadow_maps_rendered = 0;
    uint32_t shadow_maps_reused = 0;
    /// Of the rendered maps, the spot and point lights' that started from their static copy: only the casters that
    /// move were drawn.
    uint32_t shadow_maps_restored = 0;
    /// The GI surface cache this frame (the camera that updated it): its cards, the pages it captured, the placements
    /// whose material changed, and the resident pages whose direct lighting is due.
    uint32_t gi_cards = 0;
    uint32_t gi_captures = 0;
    uint32_t gi_material_changes = 0;
    uint32_t gi_direct_dirty_pages = 0;
    /// The GI pages resident, and those this frame's lighting changes (a light, an occluder) marked for relighting.
    uint32_t gi_pages_used = 0;
    uint32_t gi_direct_invalidated = 0;
    /// Particle emitters: enabled in the scene, simulated this frame (the others are frozen by
    /// renderer-based culling), and drawn by this camera.
    uint32_t active_particle_emitters = 0;
    uint32_t simulated_particle_emitters = 0;
    uint32_t drawn_particle_emitters = 0;
    /// Live particles of those emitters; drawn_particles counts the instances submitted.
    uint32_t active_particles = 0;
    uint32_t simulated_particles = 0;
    uint32_t drawn_particles = 0;
    uint32_t drawn_particles_batches = 0;
    /// Emitters in the camera's frustum it did not draw, and their particles: beyond their max draw
    /// distance, smaller on screen than the project's min screen size, or past its particle budget.
    uint32_t skipped_particle_emitters = 0;
    uint32_t skipped_particles = 0;
    /// Particle sort keys this camera sorted (on the GPU, the sorted range rounded up to a power of two).
    uint32_t sorted_particle_keys = 0;
    /// Particle slots this camera tested against its scene surfaces (collision_source::scene_surfaces): every slot up
    /// to the highest in use of the emitters it drew.
    uint32_t scene_collision_particles = 0;
    /// Emitters this camera drew with the program that takes the GI's light around their particles
    /// (particle_ambient::global_illumination).
    uint32_t gi_lit_particle_emitters = 0;

    /// Decals the camera drew after culling and fading, the instanced draws they took, and the camera runs that
    /// took the decal buffers' path (a decal writing a normal, metallic or roughness).
    uint32_t drawn_decals = 0;
    uint32_t decal_draws = 0;
    uint32_t decal_buffer_runs = 0;
    /// Full-screen passes of post-process materials.
    uint32_t post_process_material_passes = 0;
    /// Models the translucency pass drew surfaces of, and the submesh draws it took (two for a two-sided one).
    uint32_t drawn_translucent_models = 0;
    uint32_t drawn_translucent_submeshes = 0;
    /// Lines and trails: the ones in view, and the draws their geometry took (one per material in the
    /// G-buffer, one per renderer with a see-through material in the translucency pass).
    uint32_t drawn_dynamic_renderers = 0;
    uint32_t drawn_dynamic_batches = 0;
    /// Terrains: the patches the views drew, and the draws they took (one per page and patch size, one per patch with
    /// holes).
    uint32_t drawn_terrain_patches = 0;
    uint32_t terrain_draws = 0;
    /// Foliage: the plants the views drew (a plant dithering between two levels counts twice, once a submesh) without those
    /// culled on the GPU, which gpu_counts has, the draws of both, and the cells that passed the cell tests.
    uint32_t drawn_foliage_instances = 0;
    uint32_t foliage_draws = 0;
    uint32_t visible_foliage_cells = 0;
    /// Whether plants of a camera's view were culled on the GPU.
    bool has_gpu_foliage = false;
    /// What the camera views let the GPU draw from clusters.
    cluster_stats clusters;
    /// What the shadow maps rendered this frame did.
    cluster_stats shadow_clusters;
    /// What the GPU drew of the plants and the clusters it culls, for which the device's statistics count no triangles: empty
    /// until pipeline::request_gpu_counts() is answered.
    hpp::optional<gpu_draw_counts> gpu_counts;

    // Static mesh batching statistics
    batch_stats batching_stats;

    /// Whether the GPU culled some of @p source, which it alone counts.
    auto has_gpu_draws(gpu_count_source source) const -> bool;
    /// Whether it culled some of any source.
    auto has_gpu_draws() const -> bool;

    auto anything_drawn() const -> bool
    {
        return drawn_models > 0 || drawn_static_submeshes > 0 || drawn_skinned_models > 0 || drawn_skinned_submeshes > 0 ||
               drawn_shadow_casters > 0 || drawn_submeshes_for_shadows > 0 || drawn_skinned_submeshes_for_shadows > 0 || drawn_lights > 0 || drawn_lights_casting_shadows > 0 || drawn_particles > 0 ||
               drawn_particles_batches > 0;
    }
    
    /**
     * @brief Add batch statistics to the pipeline stats
     * @param stats Batch statistics to accumulate
     */
    void add_batch_stats(const batch_stats& stats);
    void add_stats(const pipeline_stats& stats);
};
/**
 * @class rendering_pipeline
 * @brief Base class for different rendering paths in the ACE framework.
 */
/// What lit particles read from the scene for one view (pipeline.cpp).
struct particle_scene_lighting;

/**
 * @brief The meshes of the translucency pass (graph_material::is_forward) a view draws among its particle batches: one
 * entry per draw, sorted as particles sort (sort priority, then far to near), and what draws one.
 */
struct translucent_mesh_list
{
    struct key
    {
        int32_t sort_priority = 0;
        /// Squared distance from the camera, as particle batches measure theirs.
        float distance = 0.0f;
    };
    std::vector<key> keys;
    /// Draws entry @p index into @p view, binding its light with pipeline::bind_forward_lighting.
    std::function<void(bgfx::ViewId view, size_t index)> draw;
    /// Some surface of the entries is Order Independent: draw_order_independent draws every such surface, in any
    /// order, into the order-independent targets. Their composite sorts among the entries and the particles as one
    /// object: at order_independent_key, the lowest Sort Priority of their models and the distance to the middle of
    /// the box around them all.
    bool has_order_independent = false;
    std::function<void(bgfx::ViewId view)> draw_order_independent;
    key order_independent_key;
    /// Draws the motion of the entries' surfaces that Write Velocity into the velocity buffer's @p view; empty when none
    /// does.
    std::function<void(bgfx::ViewId view)> draw_velocity;
    /// A sorted surface of the entries writes its depth (Depth Prepass): the pass keeps the opaque depth first.
    bool has_depth_prepass = false;
    /// What the entries' surfaces read of the scene behind them (material_scene_texture_bits: the colour and the depth):
    /// the pass copies the lit scene and the depth for them.
    uint32_t scene_textures = 0;

    /// Nothing to draw: no sorted entry and no Order Independent surface.
    auto is_empty() const -> bool
    {
        return keys.empty() && !has_order_independent;
    }
};

/// The reflection probe a surface of the translucency pass reflects (mg_forward.sh u_fwd_probe): none, a sphere or a
/// box, with its prefiltered cubemap.
struct forward_probe
{
    enum class kind : uint8_t
    {
        none,
        sphere,
        box,
    };
    kind type = kind::none;
    bgfx::TextureHandle cubemap = BGFX_INVALID_HANDLE;
    /// (position, influence radius), (mips, intensity x the CPU's pre-exposure, 1 when prefiltered, 0), (a box's half
    /// extents, transition distance), (the capture point's offset from the position, 0).
    std::array<math::vec4, 4> data{};
    /// A box's world to its -1..1 space.
    math::mat4 inv_world{1.0f};
};

/// Whether translucent draw @p a draws before @p b: the lower sort priority first, then the farther.
auto is_drawn_before(const translucent_mesh_list::key& a, const translucent_mesh_list::key& b) -> bool;

class pipeline
{
public:
    using uptr = std::unique_ptr<pipeline>;
    using sptr = std::shared_ptr<pipeline>;
    using wptr = std::weak_ptr<pipeline>;

    /**
     * @enum visibility_query
     * @brief Flags for visibility queries.
     */
    enum visibility_query : uint32_t
    {
        not_specified = 1 << 0,        ///< No specific visibility query.
        is_static = 1 << 2,            ///< Query for static entities.
        is_shadow_caster = 1 << 3,     ///< Query for shadow casting entities.
    };

    using visibility_flags = uint32_t; ///< Type alias for visibility flags.
    using pipeline_flags = uint32_t;

    /**
     * @brief Describes which high-level pipeline path is executing.
     * Pass enablement is controlled separately via @c run_params::pflags.
     */
    enum class pipeline_run_type : std::uint8_t
    {
        /// Main camera / viewport rendering (post-processing, UI, probe build, etc.).
        camera = 0,
        /// Single cubemap face capture for reflection probe baking.
        reflection_probe_capture = 1,
    };

    struct run_params
    {
        visibility_flags vflags = visibility_query::not_specified;

        pipeline_run_type run_type = pipeline_run_type::camera;

        /// Deferred pipeline only: bitmask of enabled passes (@c deferred::pipeline_steps).
        pipeline_flags pflags = 0xFFFFFFFFu;

        /// The user is editing the scene in this view (a gizmo or a property being dragged): GI
        /// shortens its histories and traces more of its cache.
        bool is_being_edited = false;

        /// Forces RGBA16F G/L/R buffers even when @c fill_hdr_params is unset.
        /// Reflection probe captures strip the post stack (including tonemapping)
        /// but must still light in HDR: their result feeds an RGBA16F cubemap and
        /// ultimately IBL, so an LDR-clamped capture is silently wrong.
        bool force_hdr_buffers = false;

        std::function<void(assao_pass::run_params& params)> fill_assao_params;
        std::function<void(auto_exposure_pass::run_params& params)> fill_auto_exposure_params;
        std::function<void(bloom_pass::run_params& params)> fill_bloom_params;
        std::function<void(tonemapping_pass::run_params& params)> fill_hdr_params;
        std::function<void(fxaa_pass::run_params& params)> fill_fxaa_params;
        std::function<void(taa_pass::run_params& params)> fill_taa_params;
        /// When set with @c fill_taa_params, applies jitter / temporal AA state to the camera (typically @c camera::set_aa_data).
        /// When TAA is off, leave empty; the deferred path resets AA on the camera.
        std::function<void(camera&, const usize32_t& viewport_size)> apply_taa_params;
        std::function<void(ssr_pass::run_params& params)> fill_ssr_params;
        std::function<void(ssil_pass::run_params& params)> fill_ssil_params;
        std::function<void(gtao_pass::run_params& params)> fill_gtao_params;
        /// Global illumination. Unset means off, exactly like the hooks above -- the feature runs only
        /// where a gi_component asks for it.
        std::function<void(gi_settings&)> fill_gi_params;
        /// Height fog (fog_pass). Unset means off, like the hooks above.
        std::function<void(fog_pass::run_params& params)> fill_fog_params;
        /// Camera runs: the post-process materials the volumes and the camera run, each with its blended weight and
        /// parameters, in the order they run (resolve_post_process_materials).
        std::vector<post_process_material_draw> post_process_materials;
        /// Camera runs: how much of the traced effects the volumes turn on (resolve_post_process_volumes).
        effect_weights weights;

        /// Camera runs: the fraction of the render resolution the scene renders at, from MIN_RENDER_SCALE to 1.
        /// The finished scene is resampled into the output, at the camera's viewport size.
        float render_scale = 1.0f;
        /// Camera runs: the size the scene renders at before the render scale; empty: the camera's viewport
        /// size. A view can render a resolution of its own this way while its viewport keeps the size it is
        /// shown at, which the screen helpers and the picking work in.
        usize32_t render_resolution{};
        /// Camera runs: give the output a depth at its size that outlasts the run (the OBUFFER_DEPTH frame
        /// buffer), for what draws over the finished image with the scene's depth after the run, such as gizmos
        /// and a grid. At the output's size it is the scene's depth itself, which then outlasts the run too;
        /// otherwise the upscale fills a depth of the output's own. Off, the scene's depth lasts for the run.
        bool needs_output_depth = false;

        /// The features the run may use. apply_feature_limits applies them to the hooks above; the shadow
        /// and lighting passes render every light as limit_light limits it.
        feature_limits limits;

        /// Camera runs: the reflection probe faces the run renders come from the frame's budget, which every camera
        /// of the frame shares (graphics.reflection_probe_faces_per_frame). Off, the run bakes its probes whole: an
        /// asset preview takes its picture in one render, with its reflections resolved.
        bool shares_probe_face_budget = true;

        /// Static meshes draw from clusters (graphics.cluster_rendering): in the G-buffer of camera runs (cluster_pass) and
        /// in every run's shadow maps (shadow::shadow_cluster_draws). apply_feature_support clears it where the device cannot.
        /// Off in a view on the engine's defaults: a thumbnail would build the clusters of its mesh for one picture.
        bool draws_clusters = false;
        /// The error a cluster may have in the G-buffer, in pixels of a view UNSEEN_ERROR_VIEW_HEIGHT high
        /// (graphics.cluster_pixel_error). A shadow map goes by its own texels.
        float cluster_pixel_error = UNSEEN_CLUSTER_PIXEL_ERROR;
        /// Compute shaders draw the small triangles of clusters in the G-buffer (graphics.cluster_small_triangles).
        bool fills_cluster_triangles = false;

        /// Camera runs: called with the lit scene after temporal AA and the scene history the next frame's
        /// reflections read, before the exposure, bloom and tone curve. The image it returns, of the lit scene's
        /// size and pre-exposed alike, is what those show; null keeps the lit scene. What it draws runs in views
        /// begun inside the call. Empty: the lit scene is shown.
        std::function<gfx::frame_buffer::ptr(const lit_image& lit)> replace_lit_image;

        /// Camera runs: the color shown where nothing was drawn, as the eye picks it (sRGB), in place of the sky; it
        /// is drawn as linear light. The scene is still lit by its sky. Empty: the sky.
        hpp::optional<math::color> background_color;

        /// Camera runs: the run finishes with the light the camera sees, for a Scene Light render texture. After
        /// temporal AA and the scene history the next frame's reflections read, the lit scene goes into the output
        /// as it is: no exposure, bloom, tone curve, post-process materials, FXAA or overlays. The output holds a
        /// float format. apply_scene_light_finish sets it with the hooks that go with it.
        bool finishes_with_scene_light = false;

        /// Camera runs: the image's alpha is the share of each pixel the scene covers (coverage_alpha_pass), written
        /// after every pass that writes the image, for a camera's Transparent background. A Scene Light run, whose
        /// output has no alpha, leaves it out. apply_transparent_background sets it with the settings that go with it.
        bool transparent_background = false;
    };

    pipeline() = default;
    virtual ~pipeline() = default;

    virtual auto init(rtti::context& ctx) -> bool;

    /**
     * @brief Limits `params` to `limits`: the hooks of effects they do not allow are cleared, a view asking
     * for temporal AA under an FXAA limit gets FXAA, and `params.limits` is set for the passes that read it.
     */
    static void apply_feature_limits(run_params& params, const feature_limits& limits);

    /**
     * @brief Turns off in `params` the effects the device cannot run that no feature limit covers: GTAO (ASSAO
     * takes over when the device runs it), ASSAO and auto exposure (the camera keeps its fixed exposure).
     */
    static void apply_feature_support(run_params& params, const render_feature_support& support);

    /**
     * @brief Passes a view from its screen-space effects to the GI that replaces them, while the volumes turn the GI on
     * only partly: over the first half of its weight SSIL, and the SSR and ambient occlusion it has its own of, fade
     * out and the GI does not run; over the second half the GI fades in. Never both, which would cost both.
     *
     * After the limits and the support, so that nothing fades out for a GI that will not run.
     */
    static void hand_view_over_to_gi(run_params& params);

    /**
     * @brief Makes `params` a run that finishes with the light the camera sees (run_params::finishes_with_scene_light):
     * the hooks of the passes it leaves out are cleared, so the run renders unexposed (a pre-exposure of 1) and the
     * lit scene is linear light as the output keeps it, and its buffers stay float.
     */
    static void apply_scene_light_finish(run_params& params);

    /**
     * @brief Makes `params` a run with nothing behind its scene (run_params::transparent_background): black where the
     * scene is empty, so the image holds premultiplied alpha, and no fog over the empty background, which has nothing
     * to fog.
     */
    static void apply_transparent_background(run_params& params);

    /**
     * @brief Finds the scene's models that draw in a view, with the level of detail each draws there, in an order that
     *        holds from frame to frame.
     * @param scn The scene to gather models from.
     * @param culling The view to look for them in.
     * @param query Which models to look for.
     * @param dt The time the levels' fades advance by.
     * @param counts Takes how many models and submeshes the view keeps and turns down (pipeline_stats::visible_models
     *        and the ones after it), which costs another walk over the models; null counts nothing.
     */
    auto gather_visible_models(scene& scn,
                               const culling_view& culling,
                               visibility_flags query,
                               delta_t dt,
                               pipeline_stats* counts = nullptr) -> visibility_set_models_t;

    /**
     * @brief LOD bias applied on top of the main selection when rendering shadows.
     * 0 = shadows use the same LOD the main view would pick; positive values push shadow
     * rendering toward coarser LODs. Replaces the old behavior of always using LOD 0.
     */
    static auto get_shadow_lod_bias() -> float;
    static void set_shadow_lod_bias(float bias);

    /**
     * @brief Renders the entire scene from the camera's perspective.
     * @param scn The scene to render.
     * @param camera The camera to render from.
     * @param rview The render view.
     * @param dt The delta time.
     * @param params What the run renders and with which effects.
     * @param culling What the run draws: @p camera's own view, or another one's.
     * @return A shared pointer to the frame buffer containing the rendered scene.
     */
    virtual auto run_pipeline(scene& scn,
                              const camera& camera,
                              gfx::render_view& rview,
                              delta_t dt,
                              const run_params& params,
                              const culling_view& culling) -> gfx::frame_buffer::ptr = 0;

    /**
     * @brief Renders the entire scene from the camera's perspective to the specified output.
     * @param output The output frame buffer.
     * @param scn The scene to render.
     * @param camera The camera to render from.
     * @param rview The render view.
     * @param dt The delta time.
     * @param params What the run renders and with which effects.
     * @param culling What the run draws: @p camera's own view, or another one's.
     */
    virtual void run_pipeline(const gfx::frame_buffer::ptr& output,
                              scene& scn,
                              const camera& camera,
                              gfx::render_view& rview,
                              delta_t dt,
                              const run_params& params,
                              const culling_view& culling) = 0;

    virtual void set_debug_pass(int pass) = 0;

    /// Asks the next camera run to read back what the GPU counts of its own draws, into the statistics (gpu_counts) a few
    /// frames later. A readback stalls the frame, so nothing asks every frame.
    void request_gpu_counts();
    /// Asks the next camera run to print over its view, in the numbers of that very frame, what the GPU counts of its own draws
    /// (gpu_frame_counts::request_print): what shows them asks every frame.
    void request_gpu_counts_print(uint32_t device_triangles)
    {
        gpu_counts_.request_print(device_triangles);
    }
    /// Keeps what shaders print over the view below the top @p share of its height (shader_print::set_covered_top), which the
    /// host covers.
    void set_covered_top(float share)
    {
        shader_print_.set_covered_top(share);
    }

    /// The world-space GI visualizations to draw over the view, whatever the debug pass (the card placement).
    void set_gi_visualize_settings(const gi_visualize_pass::world_settings& settings)
    {
        gi_visualize_settings_ = settings;
    }

    /// Readback scale for the radiance-valued debug views: the indirect-diffuse view (tone
    /// mapped) takes it as an exposure factor ahead of the tone map. The cluster views allow the clusters this many times the error
    /// the image is drawn with.
    /// An instrument for debug-view tooling (viewport_set_debug_view "scale");
    /// 1 = the views as shipped. The lit path never reads it.
    virtual void set_debug_view_scale(float scale)
    {
        (void)scale;
    }

    /**
     * @brief Moves the depth a camera's culling reads (culling_view::rview) from its view @p from to @p to, where it stays
     * as it is: for a view culled for a camera that no longer moves. The camera of @p from draws a new one.
     */
    virtual void hold_culling_depth(gfx::render_view& from, gfx::render_view& to) const
    {
        (void)from;
        (void)to;
    }
    /// Whether the last run drew anything that such a depth hides.
    virtual auto reads_culling_depth() const -> bool
    {
        return false;
    }

    /// The pre-exposure @p rview rendered its last frame with (1 when the pipeline has none).
    virtual auto get_pre_exposure(gfx::render_view& rview) const -> pre_exposure_state
    {
        (void)rview;
        return {};
    }

    /// The temporal-stability instrument (temporal_probe_pass): a tool arms it for a number of
    /// frames and reads the reduced statistics once the single readback lands. Nothing is
    /// dispatched while no measurement is armed. @p is_lowpass selects the probe's low-pass lane
    /// (temporal_probe_pass::request).
    void request_temporal_probe(uint32_t frames,
                                bool is_lowpass = false,
                                bool keeps_images = false,
                                std::vector<uint32_t> marks = {})
    {
        temporal_probe_pass_.request(frames, is_lowpass, keeps_images, std::move(marks));
    }
    auto get_temporal_probe() const -> const temporal_probe_pass&
    {
        return temporal_probe_pass_;
    }
    /// Stops the temporal probe's measurement (temporal_probe_pass::cancel).
    void cancel_temporal_probe()
    {
        temporal_probe_pass_.cancel();
    }

    /**
     * @brief Draws the world-space UI documents and texts over the finished scene.
     * @param output The finished scene's color with its depth attached: the elements are drawn into the
     *        color and depth tested against the scene.
     * @param culling What the view draws of them.
     */
    virtual void run_ui_pass(scene& scn,
                             const camera& camera,
                             const culling_view& culling,
                             gfx::render_view& rview,
                             const gfx::frame_buffer::ptr& output);

    /**
     * @brief Draws the particles over the lit scene.
     * @param culling What the view draws of them, and where the lights they read fade away from.
     * @param hiz_depth This frame's Hi-Z buffer when the pipeline built one: soft particles read its
     *        first mip. Without it they read a copy of the depth buffer made for them.
     * @param use_shadow_maps The run built this camera's shadow maps: lit particles may read the sun's.
     * @param wants_reactive The view's TAA runs and reads the particles' reactive coverage; without it the
     *        particles write only the light buffer.
     * @param dt The frame's time step: the camera's velocity over it stretches the particles that stretch against
     *        it.
     * @param fog The fog the scene was composited with (fog_pass::run); the particles fog themselves with it.
     * @param limits The run's limits: lit particles read each light as they render it (limit_light).
     * @return The particles' TAA reactive coverage (R8: the largest coverage x taa_response over each pixel)
     *         when particles drew into it this frame; null otherwise.
     */
    virtual auto run_particle_pass(scene& scn,
                                   const camera& camera,
                                   const culling_view& culling,
                                   gfx::render_view& rview,
                                   const gfx::frame_buffer::ptr& output,
                                   const pre_exposure_state& pre_exposure,
                                   const gfx::texture::ptr& hiz_depth,
                                   bool use_shadow_maps,
                                   bool wants_reactive,
                                   delta_t dt,
                                   const fog_pass::shader_params& fog,
                                   const feature_limits& limits,
                                   const translucent_mesh_list* meshes = nullptr,
                                   bool include_particles = true) -> gfx::texture::ptr;

    /**
     * @brief Binds what a surface of the translucency pass reads besides its graph (mg_forward.sh) for a draw within
     * @p bounds: the sky's SH, the fog, and for a lit one the sun with its cascades, the brightest nearby lights with
     * their shadows and the reflection @p probe, and the scene's colour and depth where the surface reads them
     * (@p scene_textures, material_scene_texture_bits). A draw that @p uses_gi reads the GI's radiance cache (the "gi"
     * variants); one that @p uses_gi_reflections reads the front layer's traced reflections on the probe's stage
     * instead of the probe (the "gi_reflect" variants), or a stand-in and the radiance cache's lobe where none was
     * traced. Only inside run_particle_pass's draws of its meshes.
     */
    void bind_forward_lighting(const math::bbox& bounds,
                               bool is_lit,
                               const forward_probe& probe,
                               uint32_t scene_textures,
                               bool uses_gi = false,
                               bool uses_gi_reflections = false);
    /**
     * @brief Binds what a surface's "gi_layer" variant reads besides its graph (mg_forward.sh FORWARD_GI_LAYER): the
     * opaque scene's @p opaque_depth it keeps in front of, for its scene reads (@p scene_textures) that depth and
     * black for the colour, which the front layer does not use, and @p layer_target: xy = the view pixel of the layer
     * target's first texel, zw = 1 / the view's size (u_fwd_gi_layer).
     */
    void bind_forward_gi_layer(uint32_t scene_textures, const gfx::texture::ptr& opaque_depth, const math::vec4& layer_target);
    /// The GI's radiance cache the translucency pass's lit surfaces read in their "gi" variant (mg_forward.sh
    /// FORWARD_GI) while this run draws them: the one its GI updated this frame, else null and they draw without it.
    auto get_forward_gi_cache() const -> const gi_radiance_cache*
    {
        return forward_gi_cache_;
    }
    /// Packs into forward_light_pick_ the shadow records of the first @p light_count lights of @p lighting that
    /// @p picked names, in that order.
    void pack_forward_light_shadows(const particle_scene_lighting* lighting, const size_t* picked, uint32_t light_count);
    /// Binds the far depth in place of the sun's cascades, from @p stage on: a draw that reads them has no sun shadow.
    void bind_no_sun_shadow(uint8_t stage);
    /// Binds the shadow atlas forward_light_pick_'s shadow records read (a stand-in when none has a map).
    void bind_forward_light_shadow_atlas();

    /// Halves @p source into the view's texture @p name (the blurred copy's steps); returns the half, or null when the
    /// program cannot draw it.
    auto downsample_scene_copy(gfx::render_view& rview, const gfx::texture::ptr& source, const std::string& name)
        -> gfx::texture::ptr;

    /// Takes what the pass's surfaces and particle materials read of the scene behind them (@p scene_textures,
    /// material_scene_texture_bits): the depth (Hi-Z or a copy), a copy of the lit scene while @p limits allow it, and
    /// its blurred copy for rough refraction; invalid handles otherwise.
    void prepare_forward_scene_reads(gfx::render_view& rview,
                                     const gfx::frame_buffer::ptr& lbuffer_depth,
                                     const gfx::texture::ptr& hiz_depth,
                                     uint32_t scene_textures,
                                     const feature_limits& limits);

    /**
     * @brief Draws the order-independent translucent surfaces of @p meshes into OIT_ACCUM and OIT_WEIGHT, tested
     * against the scene depth of @p lbuffer_depth, for submit_order_independent_composite.
     * @return Whether the targets hold them.
     */
    auto run_order_independent_pass(gfx::render_view& rview,
                                    const camera& camera,
                                    const gfx::frame_buffer::ptr& lbuffer_depth,
                                    const translucent_mesh_list& meshes) -> bool;
    /// Composites what run_order_independent_pass drew over the translucency pass's targets in @p view, at its place
    /// among the sorted draws; the reactive mask too when @p has_reactive_target.
    void submit_order_independent_composite(gfx::render_view& rview, bgfx::ViewId view, bool has_reactive_target);

    /// Whether @p entity is on a layer @p render_mask draws (an entity without layers is drawn).
    static auto is_on_rendered_layer(const entt::registry& registry, entt::entity entity, const layer_mask& render_mask)
        -> bool;

    /// A scene's sun: its entity (what the GPU light buffer lists it by, gpu_light_buffer::get_light_entities), the
    /// light component, the light as the run's feature limits leave it, and the light's frame (it shines along the
    /// frame's z axis, light_component::get_light_frame).
    struct scene_sun
    {
        entt::entity entity{entt::null};
        light_component* component = nullptr;
        light settings;
        math::transform frame;

        /// Its shadow cascades for a reader that tests depths; null while it has none. ESM cascades store exponential
        /// depth, which such a test cannot read.
        auto find_cascades() const -> const shadow::shadowmap_generator*;
    };
    /// The sun of @p scn: its strongest enabled, active directional light under @p limits (limit_light), the one the
    /// fog, the lit particles and the terrain sun shadow take. None without one.
    static auto find_scene_sun(scene& scn, const feature_limits& limits) -> hpp::optional<scene_sun>;
    /// The share of the view's height @p bounds cover from @p eye (the particle budget's measure).
    static auto get_particle_screen_size(const camera& camera, const math::bbox& bounds, const math::vec3& eye) -> float;

    /// Binds what a lit particle batch reads: the sky, the sun and its shadow, the brightest nearby lights, and for a
    /// batch that draws_particles_with_gi the radiance cache. True for such a batch.
    auto bind_particle_lighting(const particle_scene_lighting& lighting, const ps_soa::render_batch& batch) -> bool;

    /// An emitter whose particles can take the GI's light, with the box they fill.
    struct particle_gi_emitter
    {
        ps_soa::emitter_handle handle;
        math::bbox bounds;
    };
    /// Whether @p emitter's sprites, trails and ribbons can take the GI's light around them in place of the sky's: its
    /// Ambient Light asks for it, the scene lights its material, the material leaves the radiance cache its two
    /// stages (fits_material_graph_particle_gi) and the particles' data is in buffers, as the cache's is.
    static auto can_light_particles_with_gi(const particle_emitter_component& emitter) -> bool;
    /// The emitters @p culling draws this frame of @p dt that can (can_light_particles_with_gi): the pipeline that
    /// runs the GI marks the radiance cache's probes around them and names the ones that fit
    /// (set_particle_gi_emitters).
    static void collect_particle_gi_emitters(scene& scn,
                                             const culling_view& culling,
                                             delta_t dt,
                                             std::vector<particle_gi_emitter>& emitters);
    /// Names the emitters whose particles read the radiance cache in this run (get_forward_gi_cache): the ones it
    /// keeps probes around. None before the run's GI has marked any.
    void set_particle_gi_emitters(const std::vector<ps_soa::emitter_handle>& emitters);
    /// Whether @p batch's particles draw with the GI's light: one emitter that set_particle_gi_emitters named, in a
    /// run whose radiance cache keeps its probes' SH.
    auto draws_particles_with_gi(const ps_soa::render_batch& batch) const -> bool;

    /// The program of a particle batch that draws with a material, begun with what the material reads bound: its
    /// textures at their particle stages, its parameters, the camera of @p view_camera and the copy of the lit scene
    /// where it reads it. An invalid handle while the material's shader is not there.
    auto begin_particle_material(const ps_soa::render_batch& batch, const ps_soa::material_draw& draw, const camera& view_camera)
        -> bgfx::ProgramHandle;

    /// u_camera_clip_planes of @p view_camera for a graph material's draw: near, far, and the texture mip bias while
    /// TAA jitters the view (the jitter integrates the slightly sharper mip's detail instead of aliasing it).
    static auto get_material_clip_planes(const camera& view_camera) -> math::vec4;

    virtual auto create_run_params(entt::handle camera_ent) const -> rendering::pipeline::run_params;
    virtual auto create_run_params(entt::handle camera_ent, scene* scn, const camera* cam) const -> rendering::pipeline::run_params;

    auto get_stats() -> pipeline_stats&
    {
        return stats_;
    }

    /// The text the last frame's debug view puts on the image (the visualize labels: the overview tiles' names),
    /// for the viewport to draw over it.
    auto get_debug_view_labels() const -> const std::vector<debug_view_label>&
    {
        return debug_view_labels_;
    }

    /// The size the last camera run rendered its scene at: its render resolution at its render scale. Empty before
    /// the first. A view reads it after the run, when the run's own targets have gone back to the shared pool.
    auto get_render_size() const -> const usize32_t&
    {
        return render_size_;
    }

    /**
     * @brief Copies @p image, a camera run's output, into @p target, the frame buffer over a Final Render Texture of
     * the same size (is_render_texture). The run's output holds display values; the texture stores them as sRGB, so a
     * material reads linear light and the UI and the editor show what the camera saw. Its own render pass, outside
     * the run that wrote @p image.
     */
    void copy_to_render_texture(gfx::render_view& rview,
                                const gfx::frame_buffer::ptr& image,
                                const gfx::frame_buffer::ptr& target);

    /**
     * @brief Copies @p image, a camera run's output, into the pixels @p rect of @p screen, which hold display values
     * as the output does; the rest of the screen keeps what it holds. The image is the rect's size. Its own render
     * pass, outside the run that wrote @p image.
     * @param blends The image holds premultiplied alpha (run_params::transparent_background) and blends over what the
     * rect holds.
     */
    void copy_to_screen(gfx::render_view& rview,
                        const gfx::frame_buffer::ptr& image,
                        const gfx::frame_buffer::ptr& screen,
                        const urect32_t& rect,
                        bool blends);

protected:
    prefilter_pass prefilter_pass_{};
    blit_pass blit_pass_{};
    depth_copy_pass depth_copy_pass_{};
    decal_pass decal_pass_{};
    post_material_pass post_material_pass_{};
    mask_pass mask_pass_{};
    upscale_pass upscale_pass_{};
    coverage_alpha_pass coverage_alpha_pass_{};
    atmospheric_pass_perez atmospheric_pass_perez_{};
    atmospheric_pass_skybox atmospheric_pass_skybox_{};
    assao_pass assao_pass_{};
    auto_exposure_pass auto_exposure_pass_{};
    bloom_pass bloom_pass_{};
    fxaa_pass fxaa_pass_{};
    fog_pass fog_pass_{};
    taa_pass taa_pass_{};
    tonemapping_pass tonemapping_pass_{};
    ssr_pass ssr_pass_{};
    hiz_pass hiz_pass_{}; ///< Hi-Z buffer generation pass
    ssil_pass ssil_pass_{};
    gtao_pass gtao_pass_{};
    gi_clipmap_compose_pass gi_clipmap_compose_pass_{}; ///< The global distance field's GPU composition
    temporal_probe_pass temporal_probe_pass_{};
    gi_gather_pass gi_gather_pass_{}; ///< The GI screen probe gather: the indirect diffuse
    ray_list gi_trace_rays_{}; ///< The rays the GI's trace stages leave to each other (gi_run_params::trace_rays)
    gi_surface_cache_pass gi_surface_cache_pass_{}; ///< The surface cache: cards, atlases and captures
    gi_reflection_pass gi_reflection_pass_{}; ///< The GI reflections, with the screen probe gather
    gi_visualize_pass gi_visualize_pass_{}; ///< The GI debug views
    shader_print shader_print_{};                 ///< The view's shader print text
    gpu_frame_counts gpu_counts_{}; ///< What the GPU counts of its own draws in the view
    scene_history_pass scene_history_pass_{}; ///< PREV_SCENE_HDR, view depth in alpha
    particle_half_res_pass particle_half_res_pass_{}; ///< Half-resolution particles and their composite

    /// What the shadow maps of every light share. Held from before the pipeline's first program: OpenGL wires those
    /// that read shadows from the uniforms it registered.
    std::shared_ptr<shadow::shadow_resources> shadow_resources_;

    /// Lit particles (particle_lighting.sh): the light they read per draw, and the stand-ins for a missing sky (zero
    /// SH) or sun shadow (far depth).
    gfx::program::uniform_ptr particle_sun_direction_uniform_{};
    gfx::program::uniform_ptr particle_sun_color_uniform_{};
    gfx::program::uniform_ptr particle_lighting_uniform_{};
    gfx::program::uniform_ptr particle_lights_uniform_{};
    gfx::program::uniform_ptr particle_irradiance_sampler_{};
    std::shared_ptr<gfx::texture> particle_no_sky_{};
    std::shared_ptr<gfx::texture> particle_no_shadow_{};
    /// What the translucency pass's surfaces read (mg_forward.sh), and the light, fog and pre-exposure gathered for
    /// the view while run_particle_pass draws them.
    gfx::program::uniform_ptr forward_sun_direction_uniform_{};
    gfx::program::uniform_ptr forward_sun_color_uniform_{};
    gfx::program::uniform_ptr forward_lighting_uniform_{};
    gfx::program::uniform_ptr forward_lights_uniform_{};
    gfx::program::uniform_ptr forward_probe_uniform_{};
    gfx::program::uniform_ptr forward_probe_inv_world_uniform_{};
    gfx::program::uniform_ptr forward_irradiance_sampler_{};
    gfx::program::uniform_ptr forward_probe_sampler_{};
    gfx::program::uniform_ptr forward_fog_volume_sampler_{};
    std::shared_ptr<gfx::texture> forward_no_probe_{};
    /// The composite of the order-independent translucent surfaces (translucency/fs_oit_composite.eshader).
    std::unique_ptr<gpu_program> oit_composite_program_{};
    gfx::program::uniform_ptr oit_accum_sampler_{};
    gfx::program::uniform_ptr oit_weight_sampler_{};
    gfx::program::uniform_ptr oit_params_uniform_{};
    std::shared_ptr<particle_scene_lighting> forward_lighting_{};
    const fog_pass::shader_params* forward_fog_{nullptr};
    math::vec4 forward_pre_exposure_{1.0f};
    bgfx::TextureHandle forward_environment_ = BGFX_INVALID_HANDLE;
    /// The copy of the lit scene and the scene's depth the view's translucent surfaces read, while they draw (invalid
    /// when not taken), and the nearby lights each is lit by (feature_limits::translucent_lights).
    bgfx::TextureHandle forward_scene_color_ = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle forward_scene_depth_ = BGFX_INVALID_HANDLE;
    /// The copy at a quarter of the view's size, blurred, that rough refracting surfaces read (invalid when not taken).
    bgfx::TextureHandle forward_scene_blurred_ = BGFX_INVALID_HANDLE;
    uint32_t forward_light_limit_{4};
    /// The translucency pass draws its coverage into TAA's reactive mask too (its second target): the mesh draws blend
    /// it as the particles do.
    bool forward_has_reactive_target_{false};
    /// get_forward_gi_cache: set by the pipeline that runs the GI around its translucency pass, with the GI's diffuse
    /// intensity (mg_forward.sh u_fwd_gi).
    const gi_radiance_cache* forward_gi_cache_{nullptr};
    float forward_gi_intensity_{1.0f};
    gfx::program::uniform_ptr forward_gi_uniform_{};
    /// set_particle_gi_emitters' emitters, by handle index, sorted.
    std::vector<uint16_t> particle_gi_emitters_{};
    /// The view's reflections are the GI's this run: surfaces with GI Reflections draw their "gi_reflect" variants, which
    /// never read the reflection probe (only the sky's would be drawn).
    bool forward_uses_gi_reflections_{false};
    /// The front layer's traced reflections those variants read (gi_reflection_pass::run_front_layer), with the pixels
    /// [min, max) it wrote this frame; null where none was traced, and they take the radiance cache's lobe. The roughness
    /// the traces end at with 1 / the roughness they fade over (u_fwd_gi.y, .z).
    gfx::texture::ptr forward_gi_reflection_{};
    math::ivec2 forward_gi_reflection_min_{};
    math::ivec2 forward_gi_reflection_max_{};
    float forward_gi_max_roughness_{0.0f};
    float forward_gi_roughness_fade_scale_{1.0f};
    gfx::program::uniform_ptr forward_gi_region_uniform_{};
    gfx::program::uniform_ptr forward_gi_layer_uniform_{};
    gfx::program::uniform_ptr forward_gi_reflection_sampler_{};
    gfx::program::uniform_ptr forward_gi_layer_depth_sampler_{};
    /// The opaque scene's depth from before Depth Prepass surfaces wrote theirs, taken only when one draws in the
    /// frame; the history (PREV_DEPTH) copies it instead of the depth the prepass changed. Null otherwise.
    gfx::texture::ptr opaque_depth_before_translucency_{};
    /// The lights picked for the last bounds a translucent draw bound, with their shadow records: a model's submeshes
    /// share its bounds and pick once. Reset with the view's lighting.
    struct forward_light_pick
    {
        const particle_scene_lighting* lighting = nullptr;
        math::bbox bounds;
        std::array<math::vec4, 12> lights{};
        uint32_t count = 0;
        std::array<math::vec4, 72> shadows{};
        bool has_shadow = false;
    };
    forward_light_pick forward_light_pick_{};
    gfx::program::uniform_ptr forward_scene_color_sampler_{};
    gfx::program::uniform_ptr forward_scene_depth_sampler_{};
    gfx::program::uniform_ptr forward_scene_blurred_sampler_{};
    /// The point and spot lights' shadow records of a lit draw (mg_forward.sh u_fwd_light_shadows) and their atlas.
    gfx::program::uniform_ptr forward_light_shadow_atlas_sampler_{};
    gfx::program::uniform_ptr forward_light_shadows_uniform_{};
    /// Halves the scene's copy for the blurred one (translucency/fs_scene_downsample.eshader).
    std::unique_ptr<gpu_program> scene_downsample_program_{};
    gfx::program::uniform_ptr scene_downsample_sampler_{};
    gfx::program::uniform_ptr scene_downsample_params_{};
    gfx::program::uniform_ptr forward_scene_uniform_{};
    /// Motion vectors of the particles that write them (their materials' velocity variants): u_prev_view_proj is last
    /// frame's view-projection.
    gfx::program::uniform_ptr particle_prev_view_proj_uniform_{};
    /// The particle overdraw debug view: when set, the particle pass also counts the layers each pixel shades
    /// into PARTICLE_OVERDRAW (R16F, cleared every frame), with its own program.
    bool is_particle_overdraw_view_{false};
    std::unique_ptr<gpu_program> particle_overdraw_program_{};
    /// Emitter handles of a view's particle draws (run_particle_pass scratch).
    std::vector<ps_soa::emitter_handle> particle_handles_scratch_{};
    /// Emitter handles of the view's emitters that collide with its scene surfaces (run_particle_pass scratch).
    std::vector<ps_soa::emitter_handle> particle_collision_scratch_{};
    /// The programs of the emitters' materials: vs_particle.eshader's graph variants with each material's particle
    /// variants (fs_material_graph_particle.sh), and what such a draw reads besides its graph.
    graph_material_programs particle_material_programs_{};
    /// The graph variants' names in the particles' data storage: unlit, lit, velocity, and lit by the GI (which only
    /// buffers hold).
    std::array<std::string, 4> particle_material_variants_{};
    gfx::program::uniform_ptr particle_clip_planes_uniform_{};
    gfx::program::uniform_ptr particle_scene_uniform_{};
    gfx::program::uniform_ptr particle_scene_color_sampler_{};
    /// u_pre_exposure of every particle draw: particles are scene lighting.
    gfx::program::uniform_ptr particle_pre_exposure_uniform_{};
    std::unique_ptr<gpu_program> world_quad_program_{};

    pipeline_stats stats_{};
    ///< See get_debug_view_labels.
    std::vector<debug_view_label> debug_view_labels_;
    ///< See get_render_size.
    usize32_t render_size_{};
    ///< See set_gi_visualize_settings.
    gi_visualize_pass::world_settings gi_visualize_settings_{};


    entt::registry cache_registry_;
    entt::entity cache_entity_;

    /// A model gather_visible_models found in the view, by its slot in the scene's model_render_records.
    struct culled_model
    {
        uint32_t slot{0};
        /// The level the model draws there, kept by its component; null when it does not draw.
        const lod_data* lods{};
    };

    /// gather_visible_models scratch, reused across calls: the models whose box is in the view, in the order of their
    /// slots.
    std::vector<culled_model> culled_models_;
    spatial::slot_hits view_hits_;
};
} // namespace rendering
} // namespace unravel
