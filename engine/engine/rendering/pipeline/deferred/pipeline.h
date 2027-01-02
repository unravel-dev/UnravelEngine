#pragma once
#include <engine/rendering/particles/ps/particle_system_soa.h>
#include "../pipeline.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/sky_radiance.h>
#include <engine/rendering/light.h>
#include <engine/rendering/shadow.h>
#include <engine/rendering/shadow_resources.h>
#include <engine/rendering/batch_collector.h>
#include <engine/rendering/dynamic_geometry/dynamic_geometry.h>
#include <engine/rendering/dynamic_geometry/dynamic_renderer.h>
#include <engine/rendering/instanced_mesh_source.h>
#include <engine/rendering/material_graph/graph_material_programs.h>
#include <engine/terrain/terrain_renderer.h>
#include <engine/terrain/terrain_sun_shadow.h>
#include <engine/foliage/foliage_impostor.h>
#include <engine/foliage/foliage_far_canopy.h>
#include <engine/foliage/foliage_gi_canopy.h>
#include <engine/foliage/foliage_renderer.h>
#include <hpp/optional.hpp>
#include <hpp/span.hpp>

#include <graphics/utils/font/font_manager.h>
#include <graphics/utils/font/text_buffer_manager.h>
#include <graphics/utils/font/text_metrics.h>
#include <graphics/utils/bgfx_utils.h>
#include <graphics/utils/entry/entry.h>

#include <chrono>
#include <map>

namespace unravel
{
class graph_material;
class model_render_records;
struct model_draw_ways;
class surface_cache_system;
class surface_cache_view;
class reflection_probe_component;
class probe_face_budget;
class cluster_pass;
struct probe_bake_candidate;
enum class foliage_draw_source : uint8_t;

namespace rendering
{

/// What an impostor bake draws: a mesh with a material per slot (null skips the slot, as does a forward material,
/// which no G-buffer holds), seen from the frames of a layout, each frame_size texels wide (at most what fits the
/// widest atlas, IMPOSTOR_MAX_ATLAS_SIZE).
struct impostor_bake_request
{
    std::shared_ptr<mesh> mesh_ptr;
    std::vector<std::shared_ptr<material>> materials;
    foliage_impostor_layout layout;
    uint32_t frame_size = 128;
};

/// An impostor bake's three atlases (foliage/foliage_impostor.sh), size x size RGBA8 texels each, the top row first.
struct impostor_bake_result
{
    uint32_t size = 0;
    std::vector<uint8_t> color;
    std::vector<uint8_t> normal;
    std::vector<uint8_t> subsurface;
};

/**
 * @brief The transform from mesh space to the clip space of frame @p frame of an atlas of @p frames x @p frames: the
 * frame sees the sphere at @p center of @p radius from @p direction (foliage_impostor.h's basis), x and y over the
 * radius placed in the frame's tile (the first row at the top), depth 0 at the sphere's front and 1 at its back, as
 * the engine's clip space is on every renderer it runs on.
 */
ENGINE_EXPORT auto make_impostor_frame_view_proj(const math::vec3& center,
                                                 float radius,
                                                 const math::vec3& direction,
                                                 const math::uvec2& frame,
                                                 uint32_t frames) -> math::mat4;

/// The widest impostor atlas a bake draws, in texels: frames shrink to fit it.
constexpr uint32_t IMPOSTOR_MAX_ATLAS_SIZE = 4096;

/// The texels along each frame's side of an atlas of @p frames x @p frames frames asked @p frame_size wide: as asked,
/// or less so the atlas fits IMPOSTOR_MAX_ATLAS_SIZE.
ENGINE_EXPORT auto get_impostor_frame_texels(uint32_t frames, uint32_t frame_size) -> uint32_t;

class deferred : public pipeline
{
public:
    deferred();
    ~deferred();

    /// @p mat as a graph material the G-buffer draws with its own program; null for any other material and for a
    /// surface of the translucency pass, which has no G-buffer program (an instanced source bringing one draws the
    /// stand-in).
    static auto get_g_buffer_graph(const material& mat) -> const graph_material*;

    /// Whether bake_impostor can draw @p request now: the bake's programs and each graph material's capture program
    /// are built.
    auto is_impostor_bake_ready(const impostor_bake_request& request) -> bool;

    /**
     * @brief Draws @p request's mesh with its materials from every frame of its layout into a G-buffer atlas (the card
     * capture program, clipping masked surfaces), turns it into the impostor's three atlases and reads them back:
     * @p on_done gets them a few frames later, from gfx::frame. Call it between frames, as any draw.
     * @return False, drawing nothing, while it cannot draw yet (is_impostor_bake_ready) or its targets cannot be made.
     */
    auto bake_impostor(const impostor_bake_request& request, std::function<void(impostor_bake_result&&)> on_done) -> bool;

    auto init(rtti::context& ctx) -> bool override;
    auto deinit(rtti::context& ctx) -> bool;

    auto run_pipeline(scene& scn,
                      const camera& camera,
                      gfx::render_view& rview,
                      delta_t dt,
                      const run_params& params,
                      const culling_view& culling) -> gfx::frame_buffer::ptr override;

    void run_pipeline(const gfx::frame_buffer::ptr& output,
                      scene& scn,
                      const camera& camera,
                      gfx::render_view& rview,
                      delta_t dt,
                      const run_params& params,
                      const culling_view& culling) override;
    void set_debug_pass(int pass) override;
    void set_debug_view_scale(float scale) override;
    void hold_culling_depth(gfx::render_view& from, gfx::render_view& to) const override;
    auto reads_culling_depth() const -> bool override;
    auto get_pre_exposure(gfx::render_view& rview) const -> pre_exposure_state override;

    /// Bitmask for @c pipeline::run_params::pflags (deferred path only).
    enum pipeline_steps : uint32_t
    {
        geometry_pass = 1u << 1,
        shadow_pass = 1u << 2,
        reflection_probe = 1u << 3,
        atmospheric = 1u << 5,
        particles_pass = 1u << 6,
        /// Velocity (motion vector) buffer production - UNCONDITIONAL for camera runs (a
        /// standing frame resource, like depth). Camera runs use the default full mask so
        /// this is on by default; probe captures build pflags from 0 and never set it, and
        /// clearing the bit is the opt-out for custom callers.
        velocity_pass = 1u << 7,

        full = 0xFFFFFFFFu,
    };

    void run_pipeline_impl(const gfx::frame_buffer::ptr& output,
                           scene& scn,
                           const camera& camera,
                           gfx::render_view& rview,
                           delta_t dt,
                           const run_params& params,
                           const culling_view& culling);

    /// Copies @p input into @p output, the pipeline's hand-off to a caller-owned target.
    void blit_to_output(gfx::render_view& rview,
                        const gfx::frame_buffer::ptr& input,
                        const gfx::frame_buffer::ptr& output);

    /// Which of a run's G-buffer draws a run_g_buffer_pass call makes (render_geometry).
    enum class g_buffer_phase : uint8_t
    {
        /// The first: it clears the G-buffer and starts the run's batches. With decals in view, the renderers that
        /// receive them alone.
        first,
        /// The renderers that receive no decals, drawn over the decals: no clear, and the first phase's batches kept
        /// for the velocity pass.
        after_decals,
    };

    /// Renders the VELOCITY buffer visualization (debug view @c debug_pass_velocity):
    /// hue = direction, brightness = magnitude, magenta = NaN.
    void run_velocity_debug_pass(const camera& camera,
                                 gfx::render_view& rview,
                                 const gfx::frame_buffer::ptr& output);

    /// Renders the particle overdraw (debug view @c debug_pass_particle_overdraw): the particle layers each
    /// pixel shaded as a heat ramp over the darkened image.
    void run_particle_overdraw_debug_pass(gfx::render_view& rview, const gfx::frame_buffer::ptr& output);
    /// Draws what the G-buffer's draws counted into the stencil of the run's depth as a heat ramp over @p output.
    void run_surface_overdraw_debug_pass(gfx::render_view& rview, const gfx::frame_buffer::ptr& output);
    /// Draws the layer count @p overdraw (particles, decal boxes or surfaces per pixel) as a heat ramp over @p output.
    void run_overdraw_debug_pass(const gfx::texture::ptr& overdraw, const gfx::frame_buffer::ptr& output, const char* pass_name);

    void run_assao_pass(const camera& camera,
                        gfx::render_view& rview,
                        delta_t dt,
                        const run_params& rparams);

    /// The sky's irradiance SH (run_irradiance_pass): its texture.
    struct irradiance_pass_result
    {
        gfx::texture::ptr irradiance_tex;
    };
    auto run_indirect_lighting_pass(const camera& camera,
                                    gfx::render_view& rview,
                                    const irradiance_pass_result& irradiance,
                                    bool apply_reflection,
                                    const feature_limits& limits,
                                    delta_t dt) -> gfx::frame_buffer::ptr;

    /**
     * @brief Draws the captured reflection probes into PBUFFER, the untraced reflection layer.
     *
     * Without a captured probe the layer is left unwritten (probe_layer_written_ stays false), unless
     * @p is_layer_read_by_gi: the GI reflections read it as the open sky, so it is cleared for them. A single
     * sphere probe nothing else reads the layer for is left to the indirect pass (inline_probe_).
     */
    void run_reflection_probe_pass(scene& scn,
                                   const camera& camera,
                                   gfx::render_view& rview,
                                   bool apply_probes,
                                   bool is_layer_read_by_gi,
                                   delta_t dt);

    /// Clears RBUFFER to no traced radiance (the whole pixel left to the probe layer), for a view whose traced
    /// reflections do not write every pixel this frame.
    void clear_traced_reflections();

    /// Moves RBUFFER toward no traced radiance until @p weight of the traced reflections is left: the probe layer
    /// shows through the rest.
    void fade_traced_reflections(gfx::render_view& rview, float weight);

    /// Mixes the GI's rough specular, the untraced layer of a view the GI reflections own, into PBUFFER by @p weight
    /// while the GI is not all there is (get_probe_layer_inputs then reads PBUFFER). After the GI reflections, which
    /// read the probes from it.
    void fade_in_rough_reflections(gfx::render_view& rview, float weight);

    /**
     * @brief The current run's reflection buffer @p name, borrowed at the render size when a layer first writes it.
     *
     * RBUFFER holds the traced layers (GI reflections, then SSR), premultiplied in rgb, with the share they leave
     * uncovered in alpha; PBUFFER holds the untraced layer (reflection probes, sky, the GI rough tier). The indirect
     * pass occludes the two differently (ComposeIndirectSpecular in lighting.sh). A run no layer writes reads neither
     * (get_traced_reflection_layer, get_probe_reflection_layer).
     */
    auto acquire_reflection_buffer(const hpp::string_view& name) -> const gfx::frame_buffer::ptr&;

    /// RBUFFER and PBUFFER as this run's indirect pass reads them: the buffer when this run wrote it, otherwise
    /// the constant texture holding the value it would have been cleared to.
    auto get_traced_reflection_layer(gfx::render_view& rview) const -> gfx::texture::ptr;
    auto get_probe_reflection_layer(gfx::render_view& rview) const -> gfx::texture::ptr;

    /// Renders the sky and its clouds into @p target, in the cloud mode @p limits allow (as run_cloud_shadow_pass).
    /// Fills the light buffer's far pixels with a camera's Background Color (run_params::background_color), in place
    /// of the sky.
    void run_background_color_pass(const camera& camera, gfx::render_view& rview, const math::color& color);
    void run_atmospherics_pass(const gfx::frame_buffer::ptr& target,
                               scene& scn,
                               const camera& camera,
                               gfx::render_view& rview,
                               const feature_limits& limits);

    /// Builds @p pyramid (hiz_pass::get_farthest_desc) from @p depth in @p views: mip 0, then the coarser mips.
    /// @return False when it could not.
    auto build_farthest_depth(gfx::render_view& rview,
                              const gfx::texture::ptr& depth,
                              const gfx::texture::ptr& pyramid,
                              const std::array<bgfx::ViewId, 2>& views) -> bool;

    /// The run's @p depth as a pyramid of the farthest depth under each texel, for the GI fog volume's cells behind
    /// every surface of their tile: the pyramid that hides plants and clusters when this run built one, else a pyramid borrowed for
    /// the run and built in @p views. Null without a depth or when it could not be built.
    auto find_farthest_depth(gfx::render_view& rview,
                             const gfx::texture::ptr& depth,
                             const std::array<bgfx::ViewId, 2>& views) -> gfx::texture::ptr;

    /// Renders the cloud shadow map for this run into cloud_shadow_ (before the lighting passes), from the clouds in
    /// the mode @p limits allow, so the shadows match the clouds run_atmospherics_pass draws.
    void run_cloud_shadow_pass(scene& scn, const camera& camera, gfx::render_view& rview, const feature_limits& limits);

    void run_ssr_pass(const camera& camera, gfx::render_view& rview, const run_params& rparams);

    /// @p gi_active: the GI published this frame's indirect diffuse, which the indirect pass takes over SSIL's.
    void run_ssil_pass(const camera& camera, gfx::render_view& rview, const run_params& rparams, bool gi_active);
    /// The screen-space AO of the frame, right after the G-buffer: GTAO when its volume is
    /// enabled, otherwise ASSAO - never both.
    void run_screen_ao_pass(const camera& camera, gfx::render_view& rview, delta_t dt, const run_params& rparams);
    /// Ground Truth Ambient Occlusion into the "GTAO" texture. @return true when it ran.
    auto run_gtao_pass(const camera& camera, gfx::render_view& rview, const run_params& rparams) -> bool;

    /// @param particle_reactive The particle pass's reactive coverage this frame, or null.
    auto run_taa_pass(const camera& camera,
                      gfx::render_view& rview,
                      const gfx::frame_buffer::ptr& input,
                      const run_params& rparams,
                      const gfx::texture::ptr& particle_reactive) -> gfx::frame_buffer::ptr;

    /// @param is_upscaled The output is upscaled afterwards, which adds the film grain and dither instead.
    auto run_fxaa_pass(gfx::render_view& rview,
                       const gfx::frame_buffer::ptr& input,
                       const gfx::frame_buffer::ptr& output,
                       const run_params& rparams,
                       bool is_upscaled) -> gfx::frame_buffer::ptr;

    void run_auto_exposure_pass(gfx::render_view& rview,
                                const camera& camera,
                                const gfx::frame_buffer::ptr& input,
                                const run_params& rparams,
                                delta_t dt);

    /// Builds the bloom pyramid from @p input; the tonemapper adds it (no pyramid when the bloom is off).
    auto run_bloom_pass(gfx::render_view& rview,
                        const gfx::frame_buffer::ptr& input,
                        const run_params& rparams) -> bloom_pass::composite;

    /// Local exposure measures and scales @p input, and @p bloom rides on top.
    /// @param is_upscaled The output is upscaled afterwards, which adds the film grain and dither instead.
    auto run_tonemapping_pass(gfx::render_view& rview,
                              const gfx::frame_buffer::ptr& input,
                              const bloom_pass::composite& bloom,
                              const gfx::frame_buffer::ptr& output,
                              const run_params& rparams,
                              bool is_upscaled) -> gfx::frame_buffer::ptr;
    /// Resamples the finished scene at the render size into the output `params` name, with the output noise the
    /// tone curve left.
    void run_upscale_pass(upscale_pass::run_params params, const run_params& rparams);
    /// The lit image's tone mapping operator, which the debug views that read like the frame go through (none
    /// without HDR).
    static auto get_debug_tonemapping(const run_params& rparams) -> tonemapping_method;
    /// The G-buffer visualiser's views; the indirect diffuse view goes through the lit image's tone mapping
    /// operator (get_debug_tonemapping), so it reads like the lit frame.
    void run_debug_visualization_pass(const camera& camera,
                                      gfx::render_view& rview,
                                      const gfx::frame_buffer::ptr& output,
                                      const run_params& rparams);
    /// The GI debug views (gi_visualize_pass), over the finished image; their labels into debug_view_labels_.
    void run_gi_visualize_pass(const camera& camera,
                               gfx::render_view& rview,
                               const gfx::frame_buffer::ptr& output,
                               const run_params& rparams);
    /// The GI overlays (gi_visualize_pass::draw_overlays: lines and shader_print text) over the finished image,
    /// whatever the debug view.
    void run_gi_visualize_overlays(const camera& camera,
                                   gfx::render_view& rview,
                                   const gfx::frame_buffer::ptr& output,
                                   const run_params& rparams);
    /// The world-space GI visualizations (gi_visualize_pass::draw_world), into the scene colour like
    /// translucency: ahead of the exposure and the tone map. Draws nothing unless one of them is selected.
    void run_gi_visualize_scene_color(const camera& camera,
                                      gfx::render_view& rview,
                                      const pre_exposure_state& pre_exposure);
    /// Frees what the card generation view holds while it is not the selected one.
    void release_gi_visualize_card_generation();
    /// The selected debug view over the finished image, and the GI overlays and the GPU's counts on top of whichever one it
    /// is.
    void run_debug_passes(const camera& camera,
                          gfx::render_view& rview,
                          const gfx::frame_buffer::ptr& output,
                          const run_params& rparams);

    /// Debug pass ids below this one are the G-buffer visualizer shader's own modes; every view with a larger id is
    /// dispatched by an exact match.
    static constexpr int debug_pass_gbuffer_modes = 15;
    /// Velocity buffer visualization. Selecting it forces velocity production for camera runs even when no other
    /// consumer (TAA) is active.
    static constexpr int debug_pass_velocity = 29;
    /// The screen-space AO bent normal, through the G-buffer visualization program.
    static constexpr int debug_pass_ao_bent_normals = 31;
    /// Auto exposure's own state, drawn as a blended panel OVER the finished image
    /// (fs_exposure_debug.eshader): an overlay, not a replacement image.
    static constexpr int debug_pass_exposure = 41;
    /// The GI debug views, ids debug_pass_gi_scene + gi_visualize_pass::view (gi_visualize_pass): the
    /// scene, lighting and update views, the physical card atlas, the card coverage, the object grid, the screen-space
    /// views and the two overviews.
    static constexpr int debug_pass_gi_scene = 42;
    static constexpr int debug_pass_gi_card_atlas = 43;
    static constexpr int debug_pass_gi_card_coverage = 44;
    static constexpr int debug_pass_gi_scene_albedo = 45;
    static constexpr int debug_pass_gi_surface_cache = 46;
    static constexpr int debug_pass_gi_object_grid = 47;
    static constexpr int debug_pass_gi_scene_direct = 48;
    static constexpr int debug_pass_gi_scene_indirect = 49;
    static constexpr int debug_pass_gi_reflection_rays = 50;
    static constexpr int debug_pass_gi_reflection_view = 51;
    static constexpr int debug_pass_gi_geometry_normals = 52;
    static constexpr int debug_pass_gi_scene_normals = 53;
    static constexpr int debug_pass_gi_scene_emissive = 54;
    static constexpr int debug_pass_gi_card_weights = 55;
    static constexpr int debug_pass_gi_direct_lighting_updates = 56;
    static constexpr int debug_pass_gi_indirect_lighting_updates = 57;
    static constexpr int debug_pass_gi_radiosity_frames = 58;
    static constexpr int debug_pass_gi_screen_probe_frames = 59;
    static constexpr int debug_pass_gi_overview = 60;
    static constexpr int debug_pass_gi_performance_overview = 61;
    /// The particle layers each pixel shaded (the particle pass counts them, fs_particle_overdraw_debug.eshader
    /// draws them blended over the finished image).
    static constexpr int debug_pass_particle_overdraw = 62;
    /// The decal box fragments each pixel shaded (decal_pass counts them; the overdraw debug pass draws them).
    static constexpr int debug_pass_decal_overdraw = 63;
    /// How much of the sun the terrains' sun shadow map leaves each pixel's surface
    /// (terrain/fs_terrain_sun_shadow_debug.eshader), blended over the finished image.
    static constexpr int debug_pass_terrain_sun_shadow = 64;
    /// The clusters of the models' meshes (cluster_pass), a color a triangle, a cluster and a level of detail: ids
    /// debug_pass_cluster_triangles + cluster_pass::debug_view.
    static constexpr int debug_pass_cluster_triangles = 65;
    static constexpr int debug_pass_clusters = 66;
    static constexpr int debug_pass_cluster_levels = 67;
    static constexpr auto is_cluster_debug_pass(int pass) -> bool
    {
        return pass >= debug_pass_cluster_triangles && pass <= debug_pass_cluster_levels;
    }
    /// How often the G-buffer shaded each pixel, and how many surfaces it was sent there, hidden ones too: counted in the
    /// stencil of the scene's depth.
    static constexpr int debug_pass_surface_overdraw = 68;
    static constexpr int debug_pass_surface_layers = 69;
    static constexpr auto is_surface_overdraw_debug_pass(int pass) -> bool
    {
        return pass == debug_pass_surface_overdraw || pass == debug_pass_surface_layers;
    }
    /// Draws the selected cluster debug view over @p output.
    void run_cluster_debug_pass(const camera& camera, gfx::render_view& rview, const gfx::frame_buffer::ptr& output);
    /// Draws the Terrain Sun Shadow debug view over @p output from the run's map (terrain_sun_shadow_).
    void run_terrain_sun_shadow_debug_pass(const camera& camera, gfx::render_view& rview, const gfx::frame_buffer::ptr& output);
    void run_exposure_debug_pass(gfx::render_view& rview,
                                 const gfx::frame_buffer::ptr& output,
                                 const run_params& rparams);
    /// The surface cache for this frame under the view's @p scene_settings: card placement and resolution,
    /// captures rasterized with the G-buffer program (one orthographic view per page), copied into the physical
    /// atlases, then lit (direct lighting and the final combine).
    void run_gi_surface_cache(const camera& camera,
                              gfx::render_view& rview,
                              surface_cache_system& gi_scene,
                              const gi_settings::scene_settings& scene_settings);
    /// Rasterizes this frame's card captures, one orthographic view per page.
    void capture_gi_cards(const camera& camera, const surface_cache_system& gi_scene);

    /// Whether a gi_component asks this run for GI while the surface cache runs.
    static auto is_gi_requested(const run_params& rparams) -> bool;
    /// Resolves the blended gi_settings for this run from the volume hooks; false = GI off, also for a camera of
    /// another scene than the one the frame's GI describes (surface_cache_system::is_world_scene).
    auto resolve_gi_settings(const run_params& rparams, gi_settings& gi) -> bool;

    /// Whether the GI reflections own this view's reflection buffers: a camera run with the probe stack and
    /// float buffers and GI with its reflections enabled. SSR and the reflection probes then step aside (no
    /// other specular composites under the GI's).
    auto gi_reflections_own_view(const run_params& rparams) -> bool;

    /// Whether the GI reflections leave the view no use for the scene's local reflection probes: they own the view and
    /// are all there is. While the volumes fade them in, the probes still give the rest.
    auto gi_reflections_replace_probes(const run_params& rparams) -> bool;
    /// Whether SSR traces this view: a camera run with the probe stack and SSR on, unless the GI reflections own it.
    auto is_ssr_wanted(const run_params& rparams) -> bool;
    /// True when the GI's short-range AO is enabled in this view: it replaces the screen-space AO at any intensity
    /// (the screen-space AO never stacks on the GI's).
    auto gi_short_range_ao_owns_view(const run_params& rparams) -> bool;

    /// The GI reflections into RBUFFER and PBUFFER after the screen probe gather of @p gather_params; true when they
    /// wrote both, every pixel.
    auto run_gi_reflection_pass(gfx::render_view& rview, const gi_run_params& gather_params) -> bool;
    /// Whether a camera run whose GI reflections own the view traces the front layer of its see-through surfaces with
    /// GI Reflections: the project's Translucent GI Reflections is on and the front programs are loaded.
    auto wants_gi_reflection_layer(const run_params& rparams) -> bool;
    /**
     * @brief Draws the front layer of the run's surfaces with GI Reflections in view and traces their reflections after
     * the opaque scene's (gi_reflection_pass::run_front_layer), for the translucency pass (gi_front_reflection_).
     * @return Whether such a surface is large enough in view; without one nothing draws or traces.
     */
    auto run_gi_reflection_layer(const camera& camera, gfx::render_view& rview, const gi_run_params& gather_params) -> bool;
    /// The front layer's targets: its framebuffer of the normal and this frame's depth, and last frame's depth when the
    /// layer was drawn then.
    struct gi_reflection_layer_targets
    {
        gfx::frame_buffer::ptr fbo;
        gfx::texture::ptr normal;
        gfx::texture::ptr depth;
        gfx::texture::ptr prev_depth;
    };
    /// Collects into gi_reflection_layer_models_ the models whose surfaces draw in the front layer of a @p size view of
    /// @p camera: with GI Reflections, collected by the run's GI (translucent_gi_marked_), and at least
    /// gi_reflection_layer_min_pixels on screen; [@p region_min, @p region_max) is the box they cover. False when there
    /// is none.
    auto collect_gi_reflection_layer(const camera& camera, const usize32_t& size, math::ivec2& region_min, math::ivec2& region_max)
        -> bool;
    /// The front layer's targets at @p size, advancing its depth ping-pong.
    static auto acquire_gi_reflection_layer(gfx::render_view& rview, const usize32_t& size) -> gi_reflection_layer_targets;
    /// Draws gi_reflection_layer_models_ into @p targets, which cover @p region of a @p view_size view from their first
    /// texel, in front of @p opaque_depth: true when a surface drew.
    auto draw_gi_reflection_layer(const camera& camera,
                                  const gi_reflection_layer_targets& targets,
                                  const gi_reflection_pass::dispatch_region& region,
                                  const usize32_t& view_size,
                                  const gfx::texture::ptr& opaque_depth) -> bool;
    /// Traces the drawn layer over @p region with targets of @p target_size and publishes the result
    /// (gi_front_reflection_).
    void trace_gi_reflection_layer(gfx::render_view& rview,
                                   const gi_run_params& gather_params,
                                   const gi_reflection_layer_targets& targets,
                                   const gi_reflection_pass::dispatch_region& region,
                                   const usize32_t& target_size);
    /// @p projection drawing a @p view_size view's @p region into a viewport of the region's size at the origin.
    static auto get_region_projection(const math::mat4& projection,
                                      const usize32_t& view_size,
                                      const gi_reflection_pass::dispatch_region& region) -> math::mat4;
    /// Releases the front layer's targets and the reflection pass's front targets, when @p rview holds them.
    static void release_gi_reflection_layer(gfx::render_view& rview);
    /// The pixels [@p min, @p max) of @p bounds in a @p size view of @p camera: the whole view when the box reaches
    /// behind the camera.
    static void get_screen_rect(const camera& camera,
                                const math::bbox& bounds,
                                const usize32_t& size,
                                math::ivec2& min,
                                math::ivec2& max);

    /// GI for a camera run that asks for it: the surface cache, the screen probe gather (published as
    /// GI_RESOLVE, its rough specular as GI_ROUGH_SPECULAR) and the reflections, which clear RBUFFER
    /// when they own the view and could not write it.
    /// @return true when the gather produced a result, which also means it needs PREV_DEPTH
    ///         snapshotted this frame for its temporal accumulation.
    auto run_gi_pass(const camera& camera, gfx::render_view& rview, const run_params& rparams) -> bool;

    /// The render view's scale of GI_RESOLVE and GI_ROUGH_SPECULAR (the gather's histories): the GI intensity.
    static constexpr const char* gi_resolve_scale = "GI_RESOLVE_SCALE";
    static auto get_gi_resolve_scale(gfx::render_view& rview) -> float;

    /// This view's inputs to the GI passes under @p gi.
    auto make_gi_run_params(const camera& camera, gfx::render_view& rview, const gi_settings& gi)
        -> gi_run_params;

    /// Renders face @p face (0-5) of @p candidate's cubemap: a nested run of the pipeline from the probe's position,
    /// into a face target borrowed for it, then copied into the probe's capture cube. False when the frame had no
    /// render passes left for the shadows of all its lights.
    auto render_reflection_probe_face(scene& scn,
                                      const probe_bake_candidate& candidate,
                                      std::uint32_t face,
                                      delta_t dt,
                                      const feature_limits& limits) -> bool;

    /// Prefilters @p probe_comp's capture cube into its product cubemap and gives the capture cube back to the shared
    /// pool.
    void prefilter_reflection_probe(reflection_probe_component& probe_comp);

    /// A light whose shadows the view being rendered needs.
    struct shadow_light
    {
        /// Its maps (light_component::acquire_shadowmap_generator).
        shadow::shadowmap_generator* generator{};
        /// Its settings as the run's feature limits leave them.
        light settings;
        /// Where it stands (light_component::get_light_frame) and what it reaches.
        math::transform frame;
        math::bsphere reach;
    };

    /// Reserves the shadow atlas tiles of the lights of shadow_lights_, before any of them renders. The camera that shows
    /// the shadows, @p render_cam, decides which need the resolution.
    void reserve_shadow_atlas_tiles(const camera& render_cam);

    /// Says once that lights got no shadows from a run whose frame had no render passes left for them
    /// (skipped_shadow_lights_).
    void warn_of_skipped_shadows();

    /// Lists a camera run's instanced sources, mesh particle emitters and scripted instance draws: the ones @p culling
    /// draws and the ones casting shadows. The run's probe captures draw none (a capture would keep one moment of their
    /// motion), but render the local lights' shadow maps, which the camera reuses, with these casters. Keeps the
    /// emitters in view simulating (renderer-based culling).
    void gather_instance_sources(scene& scn, const culling_view& culling);

    /// Builds HIZBUFFER for the passes that march it this frame, or drops it when none does.
    void run_hiz_pass(gfx::render_view& rview, const run_params& params, const usize32_t& viewport_size);

private:
    /// What one run of the pipeline renders and where (pipeline_internal.h).
    struct run_context;
    /// Makes a run current_run_ for as long as it lasts (pipeline.cpp).
    struct run_scope;
    /// The scene a run has lit (pipeline.cpp).
    struct lit_scene;

    /// A camera run's stats and instanced sources, ahead of its probe captures.
    void begin_camera_frame(const run_context& run);
    /// The reflection probes the culling camera sees that are due: each face is a run of its own, nested in this one.
    void capture_reflection_probes(const run_context& run);
    /// Captures the ones the view uses (only environment probes where the GI's reflections own it), within @p budget; the
    /// captures render every light as the run's limits limit it.
    void build_reflections(const run_context& run, probe_face_budget& budget);
    /// What the passes read: the shadow maps, the pre-exposure, the GI scene, the render targets and the camera's jitter.
    void prepare_passes(const run_context& run);
    /// The GI scene for a camera run that asks for GI: instance residency (shared by every camera, refreshed once per
    /// frame) and this view's global distance field, snapped around the camera and composed on the GPU.
    void run_gi_scene_passes(const run_context& run);
    /// The visible models into the G-buffer and the velocity buffer, then the screen-space AO over them.
    void render_geometry(const run_context& run);
    /// This run's visible models, which the G-buffer and velocity passes rasterize. Empty without the
    /// geometry step, which both passes then render nothing for.
    auto collect_visible_models(const run_context& run) -> visibility_set_models_t;
    /// Draws the visible models into the G-buffer; without subsurface in the run's limits (feature_limits::subsurface),
    /// with every subsurface color black.
    /// @param records The records of the models' scene.
    /// @param keeps_pyramid Whether this is the last phase that draws anything tested for occlusion: the pyramid of the depth
    /// after it then serves the next frame.
    void run_g_buffer_pass(const run_context& run,
                           hpp::span<const visibility_data> visibility_set,
                           model_render_records& records,
                           g_buffer_phase phase,
                           bool keeps_pyramid);
    /// Produces the per-pixel velocity (motion vector) buffer ("VELOCITY", RGBA16F, uv delta
    /// uv_curr - uv_prev): a fullscreen camera-motion pass reconstructed from depth, then the
    /// movers (has_motion models) drawn over it with true per-object motion, depth-tested
    /// EQUAL against the shared G-buffer depth. Removes the buffer when inactive.
    void run_velocity_pass(const run_context& run);
    /// Renders the shadow maps the run needs, every light as its limits limit it (limit_light): for the lights its
    /// culling view reaches, the cascades around that view's camera and with the casters that camera's shadows need.
    void build_shadows(const run_context& run);
    /// Lists the lights whose shadows the run needs into shadow_lights_, with maps to render into, and frees the maps
    /// of those that cast none any more. The one place that makes them.
    auto gather_shadow_lights(const run_context& run) -> shadow::casting_lights;
    /// Renders the maps of one of shadow_lights_, or keeps them when nothing they show changed.
    void render_light_shadows(const run_context& run, const shadow_light& item, model_render_records& records);
    /// Lists the casters of @p item into shadow_light_casters_: the models of @p records and the instanced sources that
    /// cast into a view of its maps.
    void gather_light_casters(const run_context& run, const shadow_light& item, const model_render_records& records);
    /// Lights the G-buffer with every enabled light as the run's limits limit it (limit_light).
    void run_direct_lighting_pass(const run_context& run);
    /**
     * @brief Renders the height fog (fog_pass) over the lit scene in @p target, the colour-only light buffer,
     * after the sky and the clouds and before the particles: the froxels first when its volumetric layer is on. The
     * volumetric fog reads the sun's shadow maps where the run built them.
     * @return The fog the scene was composited with, for the particles; fog off (default) when the run has no fog
     *         or the camera is orthographic.
     */
    auto run_fog_pass(const run_context& run, const gfx::frame_buffer::ptr& target) -> fog_pass::shader_params;
    /// The run's post-process materials of @p location over @p color, which the last one writes back
    /// (post_material_pass). Camera runs only.
    void run_post_process_materials(const run_context& run, material_post_process_location location, const gfx::frame_buffer::ptr& color);
    /// The post-process mask (CUSTOM_MASK and its depth) of the renderers with a Post Process Mask among @p
    /// visible, while a post-process material of the run reads it. Camera runs only.
    void run_post_process_mask_pass(const run_context& run, hpp::span<const visibility_data> visible);
    /// Builds the programs of the draws of cluster_pass_, or lets go of them.
    void want_clustered_programs(bool is_wanted);
    /// Whether they can draw this frame.
    auto begin_clustered_programs() const -> bool;
    /// Makes cluster_pass_ when @p run draws from clusters, and lets go of it otherwise.
    void update_cluster_pass(const run_context& run);
    /// What the G-buffer and the shadow maps of @p run draw static meshes from; null for their levels of detail.
    auto find_cluster_store(const run_context& run) const -> cluster_store*;
    /// Starts drawing from clusters in a phase of the G-buffer, before the phase makes its view. Null when the run draws
    /// none.
    auto begin_cluster_phase(const run_context& run, g_buffer_phase phase) -> cluster_pass*;
    /// Takes what the camera's run let the GPU draw into its statistics, and what the GPU counted of that into gpu_counts_,
    /// once every phase of the G-buffer has drawn.
    void count_gpu_draws();
    /// Adds to the batches of the G-buffer what @p ways gives them of the visible model @p drawn, at each level of detail
    /// it shows: the submeshes @p culling_cam sees. Those that @p clusters takes (null: none) go to it instead, at no level.
    /// @return Whether anything was added.
    auto collect_model_batches(const visibility_data& element,
                               const drawn_model& drawn,
                               const model_draw_ways& ways,
                               const camera& culling_cam,
                               cluster_pass* clusters) -> bool;
    /// A visible model that has submeshes no batch takes: a pass draws those one by one from its component.
    struct lone_model
    {
        visibility_data element;
        model_draw_ways ways;
    };
    /// Draws @p lone into the G-buffer @p pass.
    void draw_lone_model(gfx::render_pass& pass, const lone_model& lone, const run_context& run);
    /// The models that receive decals, at the front of the visible ones, and the others.
    struct decal_split
    {
        size_t receiver_count{};
        /// Whether some of the others is not skinned, so that clusters may draw it.
        bool has_rigid_others{};
    };
    /// Moves the models that receive decals to the front of @p visibility_set, keeping their order.
    static auto split_decal_receivers(visibility_set_models_t& visibility_set) -> decal_split;
    /// Decides whether this run has a velocity buffer, and asks the models to record their motion for it.
    void begin_velocity_recording(const run_params& params);
    /// The reflections ahead of the lighting: the probe layer, then SSR's traced layer over the Hi-Z pyramid it marches.
    void render_reflection_layers(const run_context& run);
    /// Resets the state of the reflection buffers for this run and clears RBUFFER for SSR when it traces this view.
    void begin_traced_reflections(gfx::render_view& rview, const run_params& params);
    /// Lights the G-buffer: the cloud shadow and the sky's irradiance they read, direct light, GI or SSIL, indirect light.
    /// @return The light buffer.
    auto render_lighting(const run_context& run) -> gfx::frame_buffer::ptr;
    /// Draws what goes over the lit surfaces in @p color: the sky, the fog, the particles and the GI's world views.
    auto render_sky_fog_and_particles(const run_context& run, const gfx::frame_buffer::ptr& color) -> lit_scene;
    /// run_particle_pass when this run draws particles; @return Their TAA reactive coverage, or null.
    auto render_particles(const run_context& run,
                          const gfx::frame_buffer::ptr& target,
                          const fog_pass::shader_params& fog) -> gfx::texture::ptr;
    /// The translucency pass's mesh draws of the run: the models translucent_models_ holds, by their Sort Priority and
    /// distance, and what draws one (draw_translucent_model).
    auto collect_translucent_draws(const run_context& run) -> translucent_mesh_list;
    /// Draws the surfaces of the translucency pass of translucent_models_[@p index] into @p view, lit with the light of
    /// its bounds and the reflection probe covering it: its Order Independent ones when @p order_independent, its sorted
    /// ones otherwise.
    void draw_translucent_model(bgfx::ViewId view, size_t index, const run_context& run, bool order_independent);
    /// Draws the motion of @p element's surfaces that Write Velocity into the velocity buffer's @p view, over the scene's
    /// depth, with the velocity pass's programs.
    void draw_translucent_velocity(bgfx::ViewId view, const visibility_data& element, const run_context& run);
    /// What the translucency-pass surfaces of a model need besides their draws.
    struct translucent_reads
    {
        /// A surface is Order Independent.
        bool has_order_independent = false;
        /// A surface draws sorted (not Order Independent).
        bool has_sorted = false;
        /// A surface writes its depth before its colour (Depth Prepass).
        bool has_depth_prepass = false;
        /// A surface has the "gi" variant: lit by the GI's radiance cache.
        bool has_gi_variant = false;
        /// A surface has the GI Reflections variants: it draws in the front layer the GI reflections trace from.
        bool has_gi_reflections = false;
        /// A surface writes its motion (writes_translucent_velocity).
        bool writes_velocity = false;
        /// The scene's colour and depth they read (material_scene_texture_bits).
        uint32_t scene_textures = 0;
    };
    static auto get_translucent_reads(const visibility_data& element) -> translucent_reads;
    /// Whether a surface of the translucency pass draws its motion: Write Velocity, or a Depth Prepass, whose depth
    /// replaces the scene's.
    static auto writes_translucent_velocity(const graph_material& graph) -> bool;
    /// Whether a surface of @p graph on translucent_models_[@p index] draws its "gi" variant this run: it has one, and the
    /// run's GI updated the radiance cache with its probes' SH and collected the model (collect_translucent_gi_points),
    /// its points marked where they fit.
    auto draws_with_gi(const graph_material& graph, size_t index) const -> bool;
    /// Whether a surface of @p graph on translucent_models_[@p index] draws its "gi_reflect" variant this run: it draws
    /// its "gi" variant, has GI Reflections, and the view's reflections are the GI's. It reads the front layer's traces
    /// where it is that layer, and the radiance cache's lobe elsewhere, never the probe.
    auto draws_with_gi_reflections(const graph_material& graph, size_t index) const -> bool;
    /// The fewest pixels a model's screen box covers to draw in the front layer: a smaller one takes the radiance
    /// cache's lobe. A trace costs the latency of its longest rays however few pixels it covers.
    static constexpr int64_t gi_reflection_layer_min_pixels = 64 * 64;
    /// Draws the "gi_layer" variants of translucent_models_[@p index]'s surfaces with GI Reflections into @p view, in
    /// front of the opaque @p opaque_depth, into a target placed as @p layer_target says (bind_forward_gi_layer): true
    /// when one drew.
    auto draw_gi_reflection_layer_model(bgfx::ViewId view,
                                        size_t index,
                                        const run_context& run,
                                        const gfx::texture::ptr& opaque_depth,
                                        const math::vec4& layer_target) -> bool;
    /// Adds the points of a model with @p bounds to translucent_gi_points_, coarser when it is too large for its share,
    /// and only those that fit when even the coarsest does not (the finest clipmap's, nearest the camera, first); none
    /// when no share is left or the model lies past the radiance cache's reach.
    void add_translucent_gi_points(const math::bbox& bounds, const math::vec3& eye);
    /// Adds the points of an emitter whose particles fill @p bounds (gi_radiance_cache::make_volume_points), leaving
    /// out the ones whose probes the run's other emitters mark already: false, adding none, when the box has none, has
    /// more than max_gi_points_per_model, or what it adds passes the frame's points or the emitters' probes
    /// (max_particle_gi_probes).
    auto add_particle_gi_points(const math::bbox& bounds, const math::vec3& eye) -> bool;
    /// The world points the radiance cache keeps probes around for what the run draws outside the G-buffer and lights
    /// with it: its lit see-through models, the nearest to @p eye first, each with the points that fit
    /// (add_translucent_gi_points), then its particle emitters (collect_particle_gi_points). In translucent_gi_points_
    /// (gi_run_params::surface_points); null when there is none. Marks every model with GI variants
    /// (translucent_gi_marked_).
    auto collect_translucent_gi_points(const math::vec3& eye) -> const std::vector<math::vec4>*;
    /// Whether a see-through model of the run reads the radiance cache (collect_translucent_gi_points marked one), with
    /// points or without (gi_run_params::has_surface_readers).
    auto has_translucent_gi_readers() const -> bool;
    /// Adds the points of the run's particle emitters whose Ambient Light is Global Illumination, the nearest to
    /// @p eye first, each whole or not at all, from what the models left, and names the ones that fit to the particle
    /// pass (set_particle_gi_emitters).
    void collect_particle_gi_points(const math::vec3& eye);
    /// The most points one model or emitter marks (gi_radiance_cache::make_surface_points' budget).
    static constexpr size_t max_gi_points_per_model = 1024;
    /// The most probes a run's emitters mark together: an eighth of the cache's pool, so the probes that light
    /// particles in mid-air stay a small part of what the screen's own probes read.
    static constexpr size_t max_particle_gi_probes = size_t(gi::GI_RADIANCE_CACHE_MAX_PROBES) / 8;
    /// Where the composite of the run's Order Independent surfaces sorts, seen from @p eye: the lowest Sort Priority of
    /// their models, and the distance to the middle of the box around them all.
    auto get_order_independent_key(const math::vec3& eye) const -> translucent_mesh_list::key;
    /// The reflection probe a translucent surface at @p position reflects: the smallest local probe holding it, else the
    /// view's environment probe, else none. A probe capture's surfaces reflect none, so no probe reads itself.
    auto find_forward_probe(const run_context& run, const math::vec3& position) const -> forward_probe;
    struct geom_program;
    /**
     * @brief Draws the geometry set for the next draw as the surface of forward material @p graph into @p view: picks
     * the variant (the GI's light and its traced reflections where the caller found them usable, the Order Independent
     * sums), binds the material's values and its light, and submits with the blend its Blend Mode gives, both faces
     * of a two-sided surface and its depth first where it has a prepass. @p is_mirrored says that the draw's world
     * matrix mirrors the surface (get_drawn_cull).
     * @return How many draws it made: none, the draw's bindings discarded by @p discard, while the material's
     * shader is not compiled.
     */
    auto submit_forward_surface(bgfx::ViewId view,
                                const graph_material& graph,
                                geom_program& prog,
                                const math::bbox& bounds,
                                const forward_probe& probe,
                                bool uses_gi_reflections,
                                bool uses_gi,
                                bool order_independent,
                                bool is_mirrored,
                                uint8_t discard) -> uint32_t;

    /// Geometry a camera run draws for its lines and trails: what the renderers that bind one draw put into
    /// the G-buffer, or what one renderer draws in the translucency pass, placed relative to dynamic_origin_.
    struct dynamic_draw
    {
        /// Keeps the material alive for the run.
        std::shared_ptr<material> material;
        const graph_material* graph = nullptr;
        /// dynamic_renderer::get_draw_hash of the renderer that opened the draw.
        uint64_t draw_hash = 0;
        dynamic_geometry geometry;
        math::bbox world_bounds;
        int32_t sort_priority = 0;
    };
    /// The casting lines and trails that bind one draw and stand in one cell of the world, built for the
    /// frame's camera: one caster of the frame's shadow maps, which draw it from one copy in the frame's transient
    /// buffers.
    struct dynamic_shadow_caster final : shadow_geometry_source
    {
        [[nodiscard]] auto bind_shadow_geometry() const -> bool override;
        [[nodiscard]] auto get_shadow_material() const -> const material& override;
        [[nodiscard]] auto get_shadow_key() const -> uint64_t override;
        [[nodiscard]] auto has_unbounded_shadow() const -> bool override;

        /// Keeps the material alive for the frame.
        std::shared_ptr<material> drawn;
        const graph_material* graph = nullptr;
        uint64_t draw_hash = 0;
        dynamic_geometry geometry;
        /// The point the geometry is placed relative to.
        math::vec3 origin{0.0f, 0.0f, 0.0f};
        uint64_t key = 0;
        /// The geometry's transient copy and the render frame it was made in: it is gone with that frame.
        mutable bgfx::TransientVertexBuffer vertices{};
        mutable bgfx::TransientIndexBuffer indices{};
        mutable uint32_t uploaded_frame = UINT32_MAX;
    };
    /// Builds the frame's casting lines and trails for the camera of @p run and adds their casters to
    /// instance_source_casters_. After gather_instance_sources, which empties that list. Nothing is built for a run
    /// without shadows or a scene without a light that casts them.
    void gather_dynamic_shadow_casters(const run_context& run);
    /// The caster the geometry of @p renderer goes into; null when the renderer casts nothing (Casts Shadow off, a
    /// material that casts none, a layer the run leaves out).
    auto begin_dynamic_shadow_caster(const run_context& run,
                                     entt::entity entity,
                                     dynamic_renderer& renderer,
                                     const asset_handle<material>& fallback,
                                     const math::bbox& world_bounds) -> dynamic_shadow_caster*;
    /// The caster of what @p renderer draws in the cell @p world_bounds stands in; a new one when there is none.
    auto find_dynamic_shadow_caster(const dynamic_renderer& renderer, const math::bbox& world_bounds) -> dynamic_shadow_caster&;
    /// A camera run's lines and trails in view, built for its camera: dynamic_opaque_ by what they bind and
    /// dynamic_forward_ by renderer. A probe capture draws none: it would keep one moment of what moves.
    void collect_dynamic_geometry(const run_context& run);
    /// Lets go of the materials of the first @p count entries of @p draws and empties the count.
    static void release_dynamic_draws(std::vector<dynamic_draw>& draws, size_t& count);
    /// The next entry of @p draws, emptied and set to what @p renderer draws; the list grows when it has none left.
    static auto acquire_dynamic_draw(std::vector<dynamic_draw>& draws, size_t& count, const dynamic_renderer& renderer) -> dynamic_draw&;
    /// The G-buffer draw of what @p renderer draws; a new one when none binds the same.
    auto find_dynamic_opaque_draw(const dynamic_renderer& renderer) -> dynamic_draw&;
    /// The draw the geometry of @p renderer goes into: its material's G-buffer draw, or an entry of its own in the
    /// translucency pass; null when it is out of view, on no rendered layer, or has no material to draw with yet. An
    /// unset material, and one of another domain, draws @p fallback.
    auto begin_dynamic_draw(const run_context& run,
                            entt::entity entity,
                            dynamic_renderer& renderer,
                            const asset_handle<material>& fallback,
                            const math::bbox& world_bounds) -> dynamic_draw*;
    /// After a renderer built into @p draw, which held @p index_count_before indices: counts it and grows the draw's
    /// box by @p world_bounds, or, when it built nothing, takes back the translucency entry opened for it.
    void end_dynamic_draw(dynamic_draw& draw, uint32_t index_count_before, const math::bbox& world_bounds);
    /// Whether the run has a G-buffer draw of lines or trails with anything in it.
    auto has_dynamic_opaque_geometry() const -> bool;
    /// Draws dynamic_opaque_ into the G-buffer @p pass binds.
    void submit_dynamic_geometry(gfx::render_pass& pass, const camera& camera);
    /// Draws entry @p index of dynamic_forward_ into @p view of the translucency pass.
    void draw_translucent_dynamic(bgfx::ViewId view, size_t index, const run_context& run);
    /// One tile of a terrain as a caster of the camera frame's shadow maps: the patches the camera's selection chose
    /// there, drawn with the terrain's own shadow programs.
    struct terrain_shadow_caster final : shadow_geometry_source
    {
        [[nodiscard]] auto bind_shadow_geometry() const -> bool override;
        [[nodiscard]] auto get_shadow_material() const -> const material& override;
        [[nodiscard]] auto get_shadow_key() const -> uint64_t override;
        [[nodiscard]] auto has_unbounded_shadow() const -> bool override;
        [[nodiscard]] auto draws_own_shadow() const -> bool override;
        [[nodiscard]] auto submit_own_shadow(const shadow_own_draw& draw) const -> bool override;

        terrain_renderer* renderer = nullptr;
        /// An entry of terrain_shadow_draws_.
        const terrain_draw* draw = nullptr;
        uint32_t tile = 0;
        /// The terrain's material, for the interface: the caster draws with its own programs.
        std::shared_ptr<material> shadow_material;
        uint64_t key = 0;
    };
    /// Chooses the patches of the run's terrains in view: terrain_draws_. The renderer's programs are wanted while a
    /// scene draws a terrain, and released some frames after none does.
    void collect_terrain(const run_context& run);
    /// Draws terrain_draws_ into the G-buffer @p pass binds.
    void submit_terrain(gfx::render_pass& pass, const camera& camera);
    /// Binds the terrain a mesh whose graph reads the terrain under it blends into, for its next draw: of the run's
    /// scene, the active terrain under terrain_blend_point_ (the run's camera without one), else the nearest, and the
    /// page of its tiles there.
    void bind_terrain_blend();
    /// Sets terrain_blend_point_ to where @p batch's first instance stands.
    void set_terrain_blend_point(const batch_group& batch);
    /// The camera frame's casting terrains, as one caster a tile in instance_source_casters_; after
    /// gather_instance_sources, which empties that list.
    void gather_terrain_shadow_casters(const run_context& run);
    /// Whether @p run builds the terrains' sun shadow map: a camera run with shadows, whose lighting and the probe
    /// captures in it (from ground at any distance: their cascades hold no terrain) read it, one running GI, whose
    /// cards read it, or one showing the Terrain Sun Shadow debug view.
    auto wants_terrain_sun_shadow(const run_context& run) const -> bool;
    /// Whether @p run runs the GI: a camera run a gi_component asks it of, of the scene the surface cache describes
    /// (resolve_gi_settings).
    static auto runs_gi(const run_context& run) -> bool;
    /// Whether @p run has a reader of the terrains' sun shadow map: its lighting, when @p is_read_by_lighting, its GI
    /// cards (runs_gi) or the Terrain Sun Shadow debug view.
    auto has_terrain_sun_shadow_reader(const run_context& run, bool is_read_by_lighting) const -> bool;
    /// Brings the scene's terrain sun shadow map up to date for the sun (terrain_system::get_sun_shadow), and keeps the
    /// finished one for the run's readers in terrain_sun_shadow_: its lighting, unless it leaves out the layer of a
    /// terrain that casts into it (is_terrain_sun_shadow_lit_), its GI cards and the debug view. For a run that wants
    /// it, why there is none in terrain_sun_shadow_absence_.
    void update_terrain_sun_shadow(const run_context& run);
    /// The run's terrain sun shadow map for its lighting: the sun's direct light and the volumetric fog read it beside
    /// the sun's cascades. Null without one, and in a run that leaves out a terrain that casts into it.
    auto get_lit_terrain_sun_shadow() const -> const terrain_sun_shadow::map*;
    /// The run's terrain sun shadow map as the GI cards' sunlight reads it past its shadow rays, whatever the run draws:
    /// the cards are the scene's, and their distance field holds every terrain. None without one.
    auto make_card_terrain_shadow() const -> gi_surface_cache_pass::terrain_shadow;
    /// A Foliage component as a caster of the camera frame's shadow maps: its plants, chosen once per light for every
    /// face of it at the first face that draws (select_foliage_shadows, or the GPU cull dispatched into that face's
    /// view), then drawn face by face.
    struct foliage_shadow_caster final : shadow_geometry_source
    {
        [[nodiscard]] auto bind_shadow_geometry() const -> bool override;
        [[nodiscard]] auto get_shadow_material() const -> const material& override;
        [[nodiscard]] auto get_shadow_key() const -> uint64_t override;
        [[nodiscard]] auto has_unbounded_shadow() const -> bool override;
        [[nodiscard]] auto draws_own_shadow() const -> bool override;
        [[nodiscard]] auto submit_own_shadow(const shadow_own_draw& draw) const -> bool override;

        /// Chooses the plants of the faces of @p own's light drawn this frame (@p faces, a bit a face; the faces a cached
        /// map keeps cost nothing): plans and dispatches the GPU cull into @p own's view, or selects them on the CPU where
        /// the GPU cannot cull them.
        void select_faces(const shadow_own_draw& own, uint8_t faces) const;
        /// Draws @p own's face from the light's GPU cull, or from its CPU selection.
        auto submit_gpu_face(const shadow_own_draw& own) const -> bool;
        auto submit_cpu_face(const shadow_own_draw& own) const -> bool;
        /// The submit callbacks of a shadow draw into @p own; @p is_complete turns false when a program is not built.
        auto make_shadow_submit(const shadow_own_draw& own, bool& is_complete) const -> foliage_bucket_submit;

        deferred* owner = nullptr;
        /// The component's draw input (an entry of foliage_shadow_draws_) and its selection for the last light drawn.
        foliage_view_draw* draw = nullptr;
        /// The plants it casts: all, or, while the wind blows or a material animates a type's shadow, the moving ones
        /// or the still ones.
        foliage_shadow_band band = foliage_shadow_band::all;
        /// The caster of the draw's still band, for its swaying one: the two share the still one's selection.
        const foliage_shadow_caster* selector = nullptr;
        /// The camera whose view decides each plant's level and fade-out.
        foliage_select_view camera;
        /// The material the interface asks for: the first one the plants draw.
        std::shared_ptr<material> shadow_material;
        uint64_t key = 0;
        /// The light, faces and render frame the selection in draw was made for, and the frame's records.
        mutable const void* selected_light = nullptr;
        mutable uint8_t selected_faces = 0;
        mutable uint32_t selected_frame = 0;
        mutable bgfx::InstanceDataBuffer instances{};
        /// The records of the selection that went into instances: fewer than it holds when the frame's memory ran out.
        mutable uint32_t copied_records = 0;
    };
    /// The run's Foliage components in view and their plants this view draws (foliage_draws_).
    void collect_foliage(const run_context& run);
    /**
     * @brief How a phase of the G-buffer leaves out the plants and clusters that are hidden. Its first pass draws what the
     * pyramid of the last frame's depth does not hide and puts the rest aside. Once the phase is drawn, the pyramid is built
     * anew, and a second pass draws what it does not hide of that, so what came into sight is there in the same frame.
     * A phase after the one whose pyramid serves the next frame has that to test against, and no second pass.
     */
    struct occlusion_test
    {
        /// What the first pass tests against, and whether a second follows.
        occlusion_input input;
        /// The views that build the pyramid, made in order right after the phase's own so that they run before every view made
        /// later: UINT16_MAX when it builds none.
        bgfx::ViewId pyramid_generate = UINT16_MAX;
        bgfx::ViewId pyramid_downsample = UINT16_MAX;
        /// The second pass's cull and its draws, which are submitted with the first's: UINT16_MAX without one.
        bgfx::ViewId cull = UINT16_MAX;
        bgfx::ViewId draws = UINT16_MAX;

        auto builds_pyramid() const -> bool
        {
            return pyramid_generate != UINT16_MAX;
        }
    };
    /// Draws foliage_draws_ into the G-buffer @p pass binds. A camera run's GPU cull leaves out what @p occlusion hides.
    void submit_foliage(gfx::render_pass& pass, const run_context& run, const occlusion_test& occlusion);
    /// Whether the plants the run draws can be tested for occlusion: some are culled on the GPU, on a device that does it.
    auto can_test_foliage_occlusion() const -> bool;
    /// Whether the GPU culled plants of the run so far.
    auto has_culled_foliage() const -> bool;
    /// Dispatches the second pass of this run's culls that tested occlusion into @p view, against @p pyramid (null: every
    /// plant put aside is drawn).
    void dispatch_foliage_second_pass(const run_context& run, bgfx::ViewId view, const occlusion_pyramid* pyramid);

    /// The pyramid the last camera run into @p rview left, or null.
    static auto find_occlusion_pyramid(const gfx::render_view& rview) -> const occlusion_pyramid*;
    /**
     * @brief Makes the views in which a phase tests occlusion, after the phase's own and before anything is drawn in it. A run
     * culled for another camera makes none: the depth it draws says nothing of what hides a thing from that one, whose own
     * pyramid hides nothing any more once it stopped rendering.
     * @param clusters What the phase draws from clusters, or null.
     */
    auto begin_occlusion_test(const run_context& run, const cluster_pass* clusters, bool draws_foliage) -> occlusion_test;
    /// Builds the pyramid of what the run drew so far and dispatches the second pass of the phase. With @p keeps_pyramid it serves
    /// the next frame.
    void finish_occlusion_test(const run_context& run, const occlusion_test& test, cluster_pass* clusters, bool keeps_pyramid);
    /// Lets @p pass draw into the run's G-buffer as its camera sees it.
    void bind_g_buffer_view(const run_context& run, gfx::render_pass& pass) const;
    /// Builds the pyramid of the G-buffer's depth in the views of @p test, into @p texture, with how that depth was drawn. Its
    /// texture is null when it cannot be built.
    auto build_occlusion_pyramid(const run_context& run, const occlusion_test& test, const gfx::texture::ptr& texture) -> occlusion_pyramid;
    /// Drops the pyramid of an earlier frame when @p run kept none. Its texture is left to release_unused, so one that is built
    /// again soon finds it.
    void drop_stale_occlusion(const run_context& run) const;
    /// Adds the plants the GPU drew to gpu_counts_, in view @p view.
    void add_foliage_counts(bgfx::ViewId view);
    /// Whether any of this run's entries of foliage_draws_ answers @p predicate.
    auto any_foliage_draw(bool (*predicate)(const foliage_view_draw&)) const -> bool;
    /**
     * @brief The ground a camera run's far plants take on (foliage_ground_): when a type it draws blends into the
     * ground (foliage_type::ground_blend), the scene's terrains drawn from above around the culling camera, as far as such
     * plants are drawn, with their materials as the run's own camera sees them, then packed into one texture. Before the
     * G-buffer pass, after collect_foliage.
     */
    void render_foliage_ground(const run_context& run);
    /// Metres from the camera @p culling_cam to the farthest a plant of foliage_draws_ whose type blends into the ground
    /// is drawn; 0 when none does.
    auto get_foliage_ground_reach(const camera& culling_cam) const -> float;
    /// The camera frame's casting Foliage components, as one caster each in instance_source_casters_; after
    /// gather_instance_sources, which empties that list.
    void gather_foliage_shadow_casters(const run_context& run);
    /// Fills @p draw with @p entity's plants of @p source for this frame (the Around Camera ones around the camera of
    /// @p view, without the plants its focal scale thins out); false when it has nothing to draw yet.
    auto prepare_foliage_draw(entt::registry& registry,
                              entt::entity entity,
                              foliage_draw_source source,
                              const foliage_select_view& view,
                              foliage_view_draw& draw) -> bool;
    /// The sources of a Foliage component @p run draws: a camera run grows the Around Camera plants around its culling
    /// camera, and a capture (a reflection probe's faces) draws the store alone, so it never moves the camera's ring.
    static auto get_foliage_sources(const run_context& run) -> hpp::span<const foliage_draw_source>;
    /// Chooses what @p draw draws for @p select_view: the plan of its GPU cull, or its CPU selection; counts it in
    /// foliage_draw_count_ when it draws anything.
    void select_foliage_draw(foliage_view_draw& draw, const foliage_select_view& select_view);
    /// Draws the motion of this camera run's moving plants (the wind, a World Position Offset that animates) into the
    /// velocity buffer's @p pass, over the scene's depth; @p camera_position for the offset's shaders.
    void submit_foliage_velocity(gfx::render_pass& pass, const math::transform& prev_vp, const math::vec3& camera_position);
    /// Adds @p draw of @p component, prepared for @p select_view, as a shadow caster when any of its types casts shadows.
    void add_foliage_shadow_caster(const foliage_component& component, foliage_view_draw& draw, const foliage_select_view& select_view);
    /// A camera run's lit scene into its output: the light it shows (resolve_lit_image), then the display image of
    /// finish_display_image, or for a Scene Light run (run_params::finishes_with_scene_light) the light as it is,
    /// resampled to the output's size; and the depth next frame reads.
    void finish_camera_image(const run_context& run, const lit_scene& lit);
    /// The light a camera run shows: the lit scene after temporal AA, with the scene history next frame reads taken
    /// from it, or what the run's replace_lit_image returns (get_shown_lit_image).
    auto resolve_lit_image(const run_context& run, const lit_scene& lit) -> gfx::frame_buffer::ptr;
    /// The display image of @p resolved into the run's output: post-processing, overlays, the upscale of a scaled
    /// run, and for a Transparent background the alpha (run_coverage_alpha_pass).
    void finish_display_image(const run_context& run, const gfx::frame_buffer::ptr& resolved);
    /// The share of each pixel the scene covers, as the alpha of the run's output (run_params::transparent_background).
    void run_coverage_alpha_pass(const run_context& run);
    /// The image the exposure, bloom and tone curve show for the lit scene @p resolved: what the run's
    /// replace_lit_image returns, else @p resolved.
    auto get_shown_lit_image(const run_context& run, const gfx::frame_buffer::ptr& resolved) -> gfx::frame_buffer::ptr;
    /// Auto exposure, bloom, the tone curve and FXAA of the light @p resolved, into @p output.
    /// @param is_upscaled The output is upscaled afterwards, which adds the film grain and dither instead.
    void render_post_processing(const run_context& run,
                                const gfx::frame_buffer::ptr& resolved,
                                const gfx::frame_buffer::ptr& output,
                                bool is_upscaled);
    /// What draws over the finished image: the world-space UI, the debug views and the shaders' printed text; then the
    /// temporal-stability instrument measures it.
    /// @param color_depth @p color with the scene's depth attached, which the UI tests against.
    void render_overlays(const run_context& run,
                         const gfx::frame_buffer::ptr& color,
                         const gfx::frame_buffer::ptr& color_depth);

    struct ref_probe_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), u_data0, "u_data0", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_data1, "u_data1", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_capture, "u_capture", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), s_tex[0], "s_tex0", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[1], "s_tex1", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[2], "s_tex2", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[3], "s_tex3", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[4], "s_tex4", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex_cube, "s_tex_cube", bgfx::UniformType::Sampler);
        }

        gfx::program::uniform_ptr u_data0;
        gfx::program::uniform_ptr u_data1;
        gfx::program::uniform_ptr u_capture;

        std::array<gfx::program::uniform_ptr, 5> s_tex;
        gfx::program::uniform_ptr s_tex_cube;

        std::unique_ptr<gpu_program> program;
    };

    struct box_ref_probe_program : ref_probe_program
    {
        void cache_uniforms()
        {
            ref_probe_program::cache_uniforms();

            cache_uniform(program.get(), u_data2, "u_data2", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_inv_world, "u_inv_world", bgfx::UniformType::Mat4);
        }
        gfx::program::uniform_ptr u_inv_world;
        gfx::program::uniform_ptr u_data2;

    } box_ref_probe_program_;

    struct sphere_ref_probe_program : ref_probe_program
    {
    } sphere_ref_probe_program_;

    struct geom_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), u_camera_wpos, "u_camera_wpos", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_camera_clip_planes, "u_camera_clip_planes", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_lod_params, "u_lod_params", bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr u_camera_wpos;
        gfx::program::uniform_ptr u_camera_clip_planes;
        gfx::program::uniform_ptr u_lod_params;

        std::unique_ptr<gpu_program> program;
        /// The variant of vs_deferred_geom.eshader the program draws with; a graph material drawn in its place takes
        /// the same one.
        std::string vertex_variant;
        /// The variant of a graph material's shader drawn in its place (material_graph_compiler: default, card_capture).
        std::string graph_fragment_variant{gfx::shader::DEFAULT_VARIANT};
    };

    /// The geometry program of the surface cache card captures: each draw brings its own world -> clip transform, so
    /// one pass draws every capture into its tile of the capture atlas (vs_deferred_geom.eshader#card_capture).
    struct card_capture_program : geom_program
    {
        void cache_uniforms()
        {
            geom_program::cache_uniforms();
            cache_uniform(program.get(), u_card_capture_view_proj, "u_card_capture_view_proj", bgfx::UniformType::Mat4);
            cache_uniform(program.get(), u_card_capture_clip, "u_card_capture_clip", bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr u_card_capture_view_proj;
        /// x = 1 clips masked surfaces (an impostor bake), 0 keeps every texel (the GI's cards).
        gfx::program::uniform_ptr u_card_capture_clip;
    };

    geom_program geom_program_;
    geom_program geom_program_skinned_;
    geom_program geom_program_instanced_;
    /// The instanced program of batches whose instances carry per-instance material values
    /// (vs_deferred_geom.eshader#instanced_material, instance_material_vertex_data).
    geom_program geom_program_instanced_material_;
    /// Both for the draws of cluster_pass_ (vs_deferred_geom.eshader#clustered*), there while it is.
    geom_program geom_program_clustered_;
    geom_program geom_program_clustered_material_;
    /// The instanced skinned programs (vs_deferred_geom.eshader#skinned_instanced*, skinned_instance_vertex_data and
    /// skinned_instance_material_vertex_data); the bones come from the skinning palette buffer.
    geom_program geom_program_skinned_instanced_;
    geom_program geom_program_skinned_instanced_material_;
    /// The baked animation program (vs_deferred_geom.eshader#skinned_baked_instanced, baked_instance_vertex_data); the bones
    /// come from the baked animation store.
    geom_program geom_program_skinned_baked_instanced_;
    card_capture_program card_capture_program_;

    /// The G-buffer and card capture programs of graph materials (graph_material), with geom_program's variants.
    graph_material_programs graph_material_programs_;
    /// This frame's prepared batches split by layout (submit_batched_geometry, submit_batched_skinned_geometry);
    /// kept for their capacity.
    std::vector<const batch_group*> plain_batches_;
    std::vector<const batch_group*> material_value_batches_;
    /// This frame's prepared batches split for the velocity pass (submit_batched_velocity, submit_batched_skinned_velocity):
    /// the movers' and those of a material whose World Position Offset animates; kept for their capacity.
    std::vector<const batch_group*> mover_batches_;
    std::vector<const batch_group*> offset_batches_;
    /// The fragment shader of the velocity programs, which graph materials whose World Position Offset moves their
    /// vertices pair with their own vertex shader (graph_material_programs::begin_moved_vertices).
    asset_handle<gfx::shader> velocity_fragment_shader_;
    /// Whether a phase of this run built the pyramid that serves the next frame. Phases after it test against that one and build
    /// none of their own.
    bool has_run_pyramid_ = false;
    /// The G-buffer pass of this run drew a graph material whose World Position Offset animates: the velocity pass
    /// looks for still models drawn with one.
    bool draws_animated_offsets_{};

    struct velocity_geom_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), u_prev_view_proj, "u_prev_view_proj", bgfx::UniformType::Mat4);
        }

        gfx::program::uniform_ptr u_prev_view_proj;

        std::unique_ptr<gpu_program> program;
    };

    velocity_geom_program velocity_program_;
    velocity_geom_program velocity_program_skinned_;
    /// The two above for a morphed model: last frame's deformed position from its previous stream.
    velocity_geom_program velocity_program_morph_;
    velocity_geom_program velocity_program_skinned_morph_;
    velocity_geom_program velocity_program_instanced_;
    velocity_geom_program velocity_program_clustered_;
    velocity_geom_program velocity_program_skinned_instanced_;
    velocity_geom_program velocity_program_skinned_baked_instanced_;
    /// The moving plants of Foliage components whose materials move no vertices: pushed by the wind at this and the
    /// frame before's time.
    velocity_geom_program velocity_program_foliage_;

    struct velocity_camera_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), s_depth, "s_depth", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_prev_view_proj, "u_prev_view_proj", bgfx::UniformType::Mat4);
        }

        gfx::program::uniform_ptr s_depth;
        gfx::program::uniform_ptr u_prev_view_proj;

        std::unique_ptr<gpu_program> program;
    } velocity_camera_program_;

    struct velocity_debug_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), s_velocity, "s_velocity", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_params, "u_params", bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr s_velocity;
        gfx::program::uniform_ptr u_params;

        std::unique_ptr<gpu_program> program;
    } velocity_debug_program_;

    /// The particle overdraw view (particles/fs_particle_overdraw_debug.eshader).
    struct particle_overdraw_debug_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), s_overdraw, "s_overdraw", bgfx::UniformType::Sampler);
        }

        gfx::program::uniform_ptr s_overdraw;

        std::unique_ptr<gpu_program> program;
    } particle_overdraw_debug_program_;

    /// Draws the static meshes: null while the runs draw none from clusters (update_cluster_pass).
    std::unique_ptr<cluster_pass> cluster_pass_;

    /// Writes a number (fs_surface_overdraw.eshader) where the stencil lets it, for the surface overdraw views: built while
    /// one is selected.
    struct surface_overdraw_debug_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), u_surface_overdraw, "u_surface_overdraw", bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr u_surface_overdraw;

        std::unique_ptr<gpu_program> program;
    } surface_overdraw_debug_program_;

    /// The Terrain Sun Shadow debug view (terrain/fs_terrain_sun_shadow_debug.eshader): built while it is selected.
    struct terrain_sun_shadow_debug_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), s_scene_depth, "s_scene_depth", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_terrain_sun_shadow, "s_terrain_sun_shadow", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_terrain_sun_shadow, "u_terrain_sun_shadow", bgfx::UniformType::Vec4, 3);
        }

        gfx::program::uniform_ptr s_scene_depth;
        gfx::program::uniform_ptr s_terrain_sun_shadow;
        gfx::program::uniform_ptr u_terrain_sun_shadow;

        std::unique_ptr<gpu_program> program;
    } terrain_sun_shadow_debug_program_;

    /// The exposure overlay (exposure/fs_exposure_debug.eshader): the adaptation trace and this
    /// frame's metering histogram, drawn blended over the lit image.
    struct exposure_debug_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), s_exposure, "s_exposure", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_exposure_history, "s_exposure_history", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_exposure_histogram, "s_exposure_histogram", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_exposure_debug_rect, "u_exposure_debug_rect", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_exposure_debug_range, "u_exposure_debug_range", bgfx::UniformType::Vec4);
            cache_uniform(program.get(),
                          u_exposure_debug_settings,
                          "u_exposure_debug_settings",
                          bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr s_exposure;
        gfx::program::uniform_ptr s_exposure_history;
        gfx::program::uniform_ptr s_exposure_histogram;
        gfx::program::uniform_ptr u_exposure_debug_rect;
        gfx::program::uniform_ptr u_exposure_debug_range;
        gfx::program::uniform_ptr u_exposure_debug_settings;

        std::unique_ptr<gpu_program> program;
    } exposure_debug_program_;

    struct color_lighting : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), u_light_position, "u_light_position", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_light_direction, "u_light_direction", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_light_data, "u_light_data", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_light_source, "u_light_source", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_contact_shadow, "u_contact_shadow", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_light_color_intensity, "u_light_color_intensity", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_camera_position, "u_camera_position", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_inv_view_proj_relative, "u_invViewProjRelative", bgfx::UniformType::Mat4);
            cache_uniform(program.get(), u_cloudShadow, "u_cloudShadow", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_cloudShadow2, "u_cloudShadow2", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_terrain_sun_shadow, "u_terrain_sun_shadow", bgfx::UniformType::Vec4, 3);

            cache_uniform(program.get(), s_tex[0], "s_tex0", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[1], "s_tex1", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[2], "s_tex2", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[3], "s_tex3", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[4], "s_tex4", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[5], "s_tex5", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[6], "s_tex6", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_cloudShadow, "s_cloudShadow", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_terrain_sun_shadow, "s_terrain_sun_shadow", bgfx::UniformType::Sampler);
        }
        gfx::program::uniform_ptr u_light_position;
        gfx::program::uniform_ptr u_light_direction;
        gfx::program::uniform_ptr u_light_data;
        /// Point and spot lights' emitter: xyz = the tube's axis scaled by its length, w = the sphere radius.
        gfx::program::uniform_ptr u_light_source;
        gfx::program::uniform_ptr u_contact_shadow;
        gfx::program::uniform_ptr u_light_color_intensity;
        gfx::program::uniform_ptr u_camera_position;
        /// The inverse of the camera-relative view-projection (get_inverse_view_projection_relative).
        gfx::program::uniform_ptr u_inv_view_proj_relative;
        gfx::program::uniform_ptr u_cloudShadow;
        gfx::program::uniform_ptr u_cloudShadow2;
        /// The terrains' sun shadow map's rows (terrain_sun_shadow.sh), and the map.
        gfx::program::uniform_ptr u_terrain_sun_shadow;
        std::array<gfx::program::uniform_ptr, 7> s_tex;
        gfx::program::uniform_ptr s_cloudShadow;
        gfx::program::uniform_ptr s_terrain_sun_shadow;

        std::shared_ptr<gpu_program> program;
    };

    struct irradiance_compute_program : uniforms_cache
    {
        void cache_uniforms()
        {
            sky.cache_uniforms();
        }
        sky_radiance_uniforms sky;

        std::unique_ptr<gpu_program> program;
    } irradiance_compute_program_;

    /// Cloud shadow map of the current run (rendered before the lighting passes, consumed by
    /// the directional light and the irradiance bake).
    atmospheric_pass_perez::cloud_shadow_result cloud_shadow_{};
    /// The sky the current run's environment SH is projected from (run_irradiance_pass).
    sky_radiance sky_radiance_{};
    /// The lights whose shadows the view being rendered needs (gather_shadow_lights), kept to reuse the allocation.
    std::vector<shadow_light> shadow_lights_;
    /// The atlas requests of the view being rendered (reserve_shadow_atlas_tiles), kept to reuse the allocation.
    std::vector<shadow::shadow_atlas_request> shadow_atlas_requests_;
    /// The lights the last build_shadows left without shadows: the frame had no render passes left for their maps.
    uint32_t skipped_shadow_lights_{};
    /// See warn_of_skipped_shadows.
    bool has_warned_of_skipped_shadows_{};

    struct indirect_lighting_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), u_camera_position, "u_camera_position", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_inv_view_proj_relative, "u_invViewProjRelative", bgfx::UniformType::Mat4);

            cache_uniform(program.get(), s_tex[0], "s_tex0", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[1], "s_tex1", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[2], "s_tex2", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[3], "s_tex3", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[4], "s_tex4", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[5], "s_tex5", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[6], "s_tex6", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_irradiance, "s_irradiance", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_ssil, "s_ssil", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_screen_ao, "s_screen_ao", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_probe_layer, "s_probe_layer", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_specular_occlusion, "s_specular_occlusion", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_screen_ao, "u_screen_ao", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_indirect_params, "u_indirect_params", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_probe_layer_params, "u_probe_layer_params", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_pre_exposure, "u_pre_exposure", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), s_probe_cube, "s_probe_cube", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_probe_sphere, "u_probe_sphere", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_probe_sample, "u_probe_sample", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_probe_capture_offset, "u_probe_capture_offset", bgfx::UniformType::Vec4);
        }
        gfx::program::uniform_ptr u_pre_exposure;
        gfx::program::uniform_ptr u_camera_position;
        gfx::program::uniform_ptr u_inv_view_proj_relative;
        std::array<gfx::program::uniform_ptr, 7> s_tex;
        gfx::program::uniform_ptr s_irradiance;
        gfx::program::uniform_ptr s_ssil;
        /// Screen-space AO texture and parameters (get_screen_ao_inputs).
        gfx::program::uniform_ptr s_screen_ao;
        gfx::program::uniform_ptr u_screen_ao;
        /// The untraced reflection layer (get_probe_layer_inputs); s_tex[5] is RBUFFER, the traced layers.
        gfx::program::uniform_ptr s_probe_layer;
        /// What s_probe_layer holds (probe_layer_inputs::params).
        gfx::program::uniform_ptr u_probe_layer_params;
        /// The GTSO table (default_textures::specular_occlusion).
        gfx::program::uniform_ptr s_specular_occlusion;
        /// x = 1 when a real GI resolve / SSIL texture feeds s_ssil, 0 when the transparent
        /// fallback does; the shader then takes the resolve outright instead of mixing the
        /// environment SH back in (fs_pbr_lighting.sh, pbr_indirect). y = 1 when that source is
        /// SSIL, which resolved the screen-space visibility per pixel and takes no screen AO.
        gfx::program::uniform_ptr u_indirect_params;
        /// The inline probe of the program that samples it in place of the layer (inline_probe).
        gfx::program::uniform_ptr s_probe_cube;
        gfx::program::uniform_ptr u_probe_sphere;
        gfx::program::uniform_ptr u_probe_sample;
        gfx::program::uniform_ptr u_probe_capture_offset;

        std::unique_ptr<gpu_program> program;

    } indirect_lighting_program_;

    /// The indirect pass that samples the view's only probe itself (PROBE_LAYER_INLINE) instead of reading the
    /// probe layer.
    indirect_lighting_program indirect_lighting_probe_program_;

    /// Each of the two programs above for a view whose screen-space AO, GI / SSIL estimate and traced reflections are
    /// all the default textures (PBR_INDIRECT_SCREEN_INPUTS 0): the same image for less per pixel.
    struct indirect_lighting_no_screen_inputs_variants
    {
        indirect_lighting_program base;
        /// Without the read of the subsurface attachment (PBR_SUBSURFACE 0), for a run whose G-buffer holds no
        /// subsurface color (gbuffer_has_subsurface_).
        indirect_lighting_program no_subsurface;
        /// Those two with less detail (PBR_INDIRECT_DETAIL 0), for a run whose limits leave it out
        /// (feature_limits::detailed_indirect_lighting).
        indirect_lighting_program low_detail;
        indirect_lighting_program no_subsurface_low_detail;
    };
    indirect_lighting_no_screen_inputs_variants indirect_lighting_no_screen_inputs_;
    indirect_lighting_no_screen_inputs_variants indirect_lighting_probe_no_screen_inputs_;

    /// The view's only reflection probe when the indirect pass samples it itself; no cubemap otherwise. Drawing
    /// a single probe into the layer first costs a full-screen pass that reads the G-buffer, and a layer the
    /// indirect pass reads back (run_reflection_probe_pass decides).
    struct inline_probe
    {
        gfx::texture::ptr cubemap;
        /// u_probe_sphere: position and influence radius.
        math::vec4 sphere{0.0f};
        /// u_probe_sample: mip count, pre-exposed intensity, prefiltered mips (0/1), source validity.
        math::vec4 sample{0.0f};
        /// u_probe_capture_offset: from that position to the point the cubemap was captured from, world axes.
        math::vec4 capture_offset{0.0f};
    };
    inline_probe inline_probe_{};

    /// The inline probe for @p probe, or none for a probe the indirect pass cannot sample itself (a box).
    auto make_inline_probe(scene& scn, entt::entity probe, gfx::render_view& rview) const -> inline_probe;

    /// Whether the active debug view reads the probe layer (run_debug_visualization_pass).
    auto is_probe_layer_debug_view() const -> bool;

    struct debug_visualization_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), u_params, "u_params", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), s_tex[0], "s_tex0", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[1], "s_tex1", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[2], "s_tex2", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[3], "s_tex3", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[4], "s_tex4", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[5], "s_tex5", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[6], "s_tex6", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[7], "s_tex7", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[8], "s_tex8", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[9], "s_tex9", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_tex[10], "s_tex10", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_pre_exposure, "u_pre_exposure", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_screen_ao, "u_screen_ao", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_visualize_indirect, "u_visualize_indirect", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_probe_layer_params, "u_probe_layer_params", bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr u_pre_exposure;
        gfx::program::uniform_ptr u_params;
        /// What s_tex[9] holds (probe_layer_inputs::params).
        gfx::program::uniform_ptr u_probe_layer_params;
        /// Screen-space AO parameters for the occlusion views (get_screen_ao_inputs).
        gfx::program::uniform_ptr u_screen_ao;
        /// The indirect diffuse view: x = tone mapping operator, y = multi-bounce albedo cap, z = 1 when the
        /// indirect diffuse is SSIL's.
        gfx::program::uniform_ptr u_visualize_indirect;
        /// 0-4 G-buffer, 5 RBUFFER, 6 environment SH, 7 GI / SSIL, 8 screen-space AO,
        /// 9 the untraced reflection layer (get_probe_layer_inputs), 10 the GTSO table.
        std::array<gfx::program::uniform_ptr, 11> s_tex;

        std::unique_ptr<gpu_program> program;

    } debug_visualization_program_;

    /// The sky's irradiance SH: baked by compute, or a flat ambient written from the CPU on a device without it.
    auto run_irradiance_pass(scene& scn, gfx::render_view& rview, const feature_limits& limits) -> irradiance_pass_result;

    /// What the sky passes of a frame read from the scene, for one scene and one set of limits.
    struct skylight_frame_params
    {
        uint64_t frame{~0ULL};
        const entt::registry* registry{};
        feature_limits limits;
        /// The strongest enabled sun's luminous intensity.
        float sun_intensity{};
        /// The scene has a skylight in effect, and it renders a skybox rather than the Perez sky.
        bool has_skylight{};
        bool is_skybox{};
        atmospheric_pass_perez::run_params perez;
        atmospheric_pass_skybox::run_params skybox;
    };
    /// The sky parameters of this frame: one walk over the scene's skylights and suns, however many runs of the frame
    /// read them (a camera and its probe faces).
    auto get_skylight_params(scene& scn, const feature_limits& limits) -> const skylight_frame_params&;

    /// Whether this run's camera cut since last frame: decided once per run.
    auto has_camera_cut(const camera& camera) -> bool;

    /// The light's shadowed program; PCF lights get the tent size their PCF offset asks for
    /// (get_pcf_tent_slot).
    auto get_light_program(const light& l) const -> const color_lighting&;
    auto get_light_program_no_shadows(const light& l) const -> const color_lighting&;

    /// What every light the direct lighting pass draws reads.
    struct light_submit_context
    {
        bgfx::ViewId view = 0;
        const run_context* run = nullptr;
        gfx::frame_buffer::ptr gbuffer;
        usize32_t buffer_size{};
        pre_exposure_state pre_exposure{};
        /// The render camera's get_inverse_view_projection_relative, once for every light of the pass.
        math::mat4 inv_view_proj_relative{1.0f};
        /// The terrains' sun shadow map the scene's sun reads (terrain_sun_shadow_), or null.
        const terrain_sun_shadow::map* terrain_shadow = nullptr;
    };

    /**
     * @brief Draws one light into the light buffer over its screen rectangle, and counts it as drawn; as culled when it
     * adds nothing to the view.
     * @param world_transform The light's place, its scale reset.
     * @param linear_color The light's linear color (the atmosphere's transmittance included for the sky's sun).
     * @param shadows The light's shadow maps, or null to draw it without a shadow.
     * @param is_sun Whether the light is the scene's sun (pipeline::find_scene_sun): with shadows, the terrains'
     *        sun shadow map shadows it too.
     */
    void submit_light(const light& light,
                      const math::transform& world_transform,
                      const math::vec3& linear_color,
                      const shadow::shadowmap_generator* shadows,
                      bool is_sun,
                      const light_submit_context& context);

    /// Lights the brightest particles of the emitters that ask for it (emitter_render_desc::light_count) give off.
    void submit_particle_lights(const light_submit_context& context);

    /// Scratch of submit_particle_lights.
    std::vector<ps_soa::particle_light> particle_lights_;
    /// Whether @p run counts its surfaces for a debug view: a camera run, on a device with a depth that has a stencil.
    auto counts_surface_overdraw(const run_context& run) const -> bool;
    /// Sets @p state for the next draw of the G-buffer, and what the draw does to the stencil (g_buffer_stencil_).
    void set_g_buffer_state(uint64_t state) const;
    /**
     * @brief Binds @p mat for the next draw of @p program's geometry and returns the program to submit it with: a
     * graph material's own (graph_material_programs_, with @p program's variants). A material whose shader is not
     * compiled yet draws with @p program, the default surface (fs_deferred_geom.eshader), with its own sidedness.
     * @p is_mirrored says that the draw's world matrix mirrors the surface (get_drawn_cull).
     */
    auto submit_geometry_material(geom_program& program, const material& mat, bool is_mirrored) -> gfx::program::handle_type_t;
    /// Binds graph material @p mat's textures, parameters and states for the next draw of @p program's geometry, whose
    /// world matrix mirrors it or not (@p is_mirrored).
    void submit_graph_material(geom_program& program, const graph_material& mat, bool is_mirrored);
    /**
     * @brief Whether batches of @p mat draw their instances' own values with @p program (an *_instance_material one):
     * a graph material only while its own program can; the default surface drawn until then reads none. Batches that
     * cannot draw with the plain program, without the values.
     */
    auto draws_instance_values(geom_program& program, const material& mat) -> bool;
    /// The graph a terrain draws @p mat with: get_g_buffer_graph's, and one reading the terrain's layers.
    static auto get_terrain_graph(const material& mat) -> const graph_material*;
    /**
     * @brief submit_geometry_material for a GI card capture with @p program. Tile @p tile of a terrain whose material
     * has Terrain Layers (@p terrain_layers, surface_cache_system::gi_source::terrain_layers; null for any other source)
     * draws its proxy with the graph and the tile's layers bound, as the terrain's patches draw.
     */
    auto submit_card_capture_material(geom_program& program, const material& mat, const terrain_draw* terrain_layers, uint32_t tile)
        -> gfx::program::handle_type_t;
    /**
     * @brief The program drawing the velocity of @p mat's draws with @p vertex_variant when its World Position Offset
     * moves the vertices, begun with the graph's values and @p camera_position (the G-buffer's) bound; null for every
     * other material, which draws with the pass's own program.
     */
    auto begin_offset_velocity_program(const material& mat, const std::string& vertex_variant, const math::vec3& camera_position)
        -> gpu_program*;
    /**
     * @brief The velocity program of one model draw's submeshes: the morph one when @p morphed (the draw binds the
     * model's previous deformed positions, model_submit_extras::morph_previous_positions) and it loaded, else the plain
     * one.
     */
    auto get_model_velocity_program(bool skinned, bool morphed) -> velocity_geom_program&;
    /**
     * @brief begin_offset_velocity_program for one model draw's submesh: the material's morph velocity variant when
     * @p morphed, else (or when the material was compiled without one) its plain one.
     */
    auto begin_model_offset_velocity_program(const material& mat, bool skinned, bool morphed, const math::vec3& camera_position)
        -> gpu_program*;
    /**
     * @brief Draws the prepared batches of @p collector instanced into the G-buffer: the batches whose instances carry
     * material values with @p material_program and MaterialLayout, the others with @p plain_program and PlainLayout.
     * @p submit(program, handle, batch, instance_count) counts each draw, sets what the program reads besides the material
     * and submits it.
     */
    template<typename PlainLayout, typename MaterialLayout, typename Submit>
    void submit_prepared_geometry(const batch_collector& collector,
                                  const camera& camera,
                                  geom_program& plain_program,
                                  geom_program& material_program,
                                  Submit&& submit);
    void submit_batched_geometry(gfx::render_pass& pass, const camera& camera);
    /// Draws what the current phase of the G-buffer drew into cluster_pass_, the second pass of @p occlusion in its view.
    void submit_cluster_geometry(gfx::render_pass& pass, const camera& camera, const occlusion_test& occlusion);
    /// The program that draws the surfaces of @p batch in submit_cluster_surfaces(), ready to run. Null while it is not, and for a batch
    /// that leaves out pixels (graph_material::draws_cluster_surface).
    auto begin_cluster_surface(const batch_group& batch) -> gpu_program*;
    /// Draws the surfaces of the small triangles that the phase drew without the rasterizer (cluster_pass::submit_surfaces),
    /// in views of their own after all others of the phase, when it has any.
    void submit_cluster_surfaces(const run_context& run);
    /// Velocity for batched movers: draws the mover instances of this frame's prepared
    /// batches (instance stream doubled with the previous world matrix) into the velocity
    /// target, depth-tested EQUAL. Batches without movers cost nothing.
    void submit_batched_velocity(gfx::render_pass& pass, const math::transform& prev_vp, const math::vec3& camera_position);
    /// Splits the prepared batches of @p decal_receivers and @p others into mover_batches_ and, those of a material whose
    /// World Position Offset animates, offset_batches_. Returns whether either got any.
    auto split_velocity_batches(const batch_collector& decal_receivers, const batch_collector& others) -> bool;
    /// Skinned batching is switched on and its G-buffer and velocity programs are usable; otherwise skinned models
    /// keep the per-draw path.
    auto is_skinned_batching_active() const -> bool;
    /// End of a run: drops the run's batches (they hold frame-lifetime pointers) and packs the skinning palettes it
    /// acquired.
    void finish_run_batches();
    /// Draws this frame's skinned batches (skinned_batch_collector_) into the G-buffer, the bones read from the
    /// skinning palette buffer.
    void submit_batched_skinned_geometry(gfx::render_pass& pass, const camera& camera);
    /// Velocity for the skinned batches the G-buffer drew: the instances whose palettes moved and those of a material
    /// whose World Position Offset animates, drawn with their current and previous palette, depth-tested EQUAL.
    void submit_batched_skinned_velocity(gfx::render_pass& pass, const math::transform& prev_vp, const math::vec3& camera_position);
    /// The device reads vertex storage buffers and the baked G-buffer and velocity programs are usable; otherwise
    /// baked animation draws are not drawn.
    auto is_baked_animation_active() const -> bool;
    /// Draws the runs the camera's instanced sources packed (source_runs_) into the G-buffer: static parts with the
    /// instanced program, baked parts with the baked program and the baked animation store.
    void submit_source_runs(gfx::render_pass& pass, const camera& camera);
    /// Velocity for the runs of the camera's instanced sources that have last frame's matrices, depth-tested EQUAL.
    void submit_source_velocity_runs(gfx::render_pass& pass, const math::transform& prev_vp, const math::vec3& camera_position);

    /// A light program and its variants without code a draw does not need, each the same image where
    /// get_light_program picks it: "_no_contact" (PBR_CONTACT_SHADOWS 0) for a light without contact shadows, and
    /// "_no_contact_no_subsurface" (PBR_SUBSURFACE 0 as well) for one in a run whose limits leave subsurface out
    /// (gbuffer_has_subsurface_). Code a uniform switches off still holds its registers on every pixel, and the light
    /// passes are register bound on mobile GPUs.
    struct light_program_variants
    {
        color_lighting full;
        color_lighting no_contact;
        color_lighting no_contact_no_subsurface;
    };
    light_program_variants color_lighting_[uint8_t(light_type::count)][uint8_t(sm_depth::count)][uint8_t(sm_impl::count)];
    /// PCF programs with the 3x3 and the 7x7 tent (common_shadow.sh PCF_TENT_SIZE); the PCF programs of
    /// color_lighting_ have the 5x5 one. Slots without a program fall back to color_lighting_.
    light_program_variants color_lighting_pcf_tent_[uint8_t(light_type::count)][uint8_t(sm_depth::count)][2];
    light_program_variants color_lighting_no_shadow_[uint8_t(light_type::count)];

    /// One light program of the arrays above and what its view's limits must allow for it to exist.
    struct light_program_slot
    {
        light_program_variants* variants{};
        std::string fragment_shader;
        /// The shadow filter its variants' names start with ("hard", "pcf_linear_tent3"); empty: no shadows.
        std::string shadow_filter;
        /// The narrowest feature_limits::max_shadow_filtering its filter runs under.
        shadow_filtering_limit min_filtering{shadow_filtering_limit::hard};
        /// A soft filter (PCSS, VSM, ESM), which needs feature_limits::soft_shadows as well.
        bool is_soft{};
    };
    /// The limits that decide which light programs exist.
    struct light_program_limits
    {
        bool contact_shadows{};
        bool subsurface{};
        bool soft_shadows{};
        shadow_filtering_limit max_shadow_filtering{};

        friend auto operator==(const light_program_limits& lhs, const light_program_limits& rhs) -> bool = default;
    };
    /// Every light program this pipeline may create, listed at init.
    std::vector<light_program_slot> light_program_slots_;
    /// The limits the light programs were last created for; none before the first update.
    hpp::optional<light_program_limits> light_program_limits_;

    /// Lists every light program's slot (light_program_slots_) and caches the uniforms they share.
    void declare_light_programs();
    /**
     * @brief Creates the light programs @p limits allow and releases the others, when they differ from the limits the
     * programs were last created for.
     *
     * Every variant the limits allow exists whether a light uses it now or not, so a light that switches its shadow
     * filter or contact shadows on during play draws without building a program. A view's limits change when the
     * project's settings do (an options menu, an authoring tool), and the programs follow then.
     */
    void update_light_programs(const feature_limits& limits);
    /**
     * @brief Builds the G-buffer and velocity programs of skinned batching when @p is_batching
     * (batch_collector::is_skinned_mesh_batching_enabled), and releases them otherwise, when that changed: a project
     * with skinned batching off never builds them, and switching it on builds them once.
     */
    void update_skinned_batch_programs(bool is_batching);
    /// Whether the skinned batching programs were last built (update_skinned_batch_programs); none before the first run.
    hpp::optional<bool> skinned_batch_programs_wanted_;
    /// Whether this pipeline's view may use @p slot under @p limits.
    static auto is_light_program_allowed(const light_program_slot& slot, const light_program_limits& limits) -> bool;
    /// Gives @p entry a program of @p fragment_shader's @p variant when @p is_wanted, and none otherwise.
    static void set_light_program(color_lighting& entry, const std::string& fragment_shader, const std::string& variant, bool is_wanted);

    /// Whether this run's G-buffer holds subsurface colors: its limits allow subsurface (feature_limits::subsurface),
    /// set by run_g_buffer_pass. Without it the G-buffer draws leave the subsurface target out (it stays black), and the
    /// light and indirect passes use their programs without the subsurface code.
    bool gbuffer_has_subsurface_{true};

    asset_handle<gfx::texture> ibl_brdf_lut_;

    // Static mesh batching system
    batch_collector batch_collector_;
    /// The skinned submeshes of this run's G-buffer, instanced by (mesh, material, LOD, submesh); cleared with
    /// batch_collector_, reused by the velocity pass.
    batch_collector skinned_batch_collector_;
    /// The runs of packed instances the G-buffer draws, then the velocity pass; cleared with batch_collector_.
    instanced_run_list source_runs_;
    /// The batches of the G-buffer's first phase while its after-decals phase collects its own: the velocity pass draws
    /// both. Cleared with batch_collector_.
    batch_collector decal_receiver_batches_;
    batch_collector decal_receiver_skinned_batches_;
    /// The visible models the G-buffer left surfaces of the translucency pass out of (graph_material::is_forward): the
    /// translucency pass draws those surfaces. Cleared with batch_collector_.
    std::vector<visibility_data> translucent_models_;
    /// The models the G-buffer drew one by one while velocity_run_active_: the velocity pass draws them so too. Cleared
    /// with batch_collector_.
    std::vector<lone_model> lone_models_;
    /// One of the batched models moves.
    bool has_batched_movers_{false};
    /// What each of translucent_models_ needs besides its draws (get_translucent_reads), taken as it is collected.
    std::vector<translucent_reads> translucent_reads_;
    /// The translucent_models_ with a sorted surface in draw order, and those with an Order Independent surface
    /// (collect_translucent_draws).
    std::vector<size_t> translucent_order_;
    std::vector<size_t> translucent_order_independent_;
    /// The indices into translucent_models_ of the models with a surface that writes its motion.
    std::vector<size_t> translucent_velocity_;
    /// The reflection probes with a capture the run's translucent surfaces may reflect, and the one each of
    /// translucent_models_ reflects (collect_translucent_draws).
    std::vector<entt::entity> translucent_probes_;
    std::vector<forward_probe> translucent_model_probes_;
    /// The run's draws of lines and trails (collect_dynamic_geometry): the lists keep their entries' memory
    /// between frames, and the counts say how many this run uses. The probe each forward one reflects, and the point
    /// their geometry is placed relative to.
    std::vector<dynamic_draw> dynamic_opaque_;
    std::vector<dynamic_draw> dynamic_forward_;
    size_t dynamic_opaque_count_ = 0;
    size_t dynamic_forward_count_ = 0;
    std::vector<forward_probe> dynamic_forward_probes_;
    math::vec3 dynamic_origin_{0.0f, 0.0f, 0.0f};
    /// The entry of dynamic_opaque_ by the draw hash that opened it, while the run collects.
    std::unordered_map<uint64_t, size_t> dynamic_opaque_lookup_;
    /// The camera frame's casters of lines and trails (gather_dynamic_shadow_casters): the entries keep
    /// their place and their memory between frames, and the count says how many this frame uses. The lookup finds
    /// one by its draw hash and cell while the frame gathers.
    std::vector<std::unique_ptr<dynamic_shadow_caster>> dynamic_shadow_casters_;
    size_t dynamic_shadow_caster_count_ = 0;
    std::unordered_map<uint64_t, size_t> dynamic_shadow_lookup_;
    /// Draws terrains: their programs, grid patches and quadtree selection.
    terrain_renderer terrain_renderer_;
    /// The scene's finished terrain sun shadow map as this run reads it (update_terrain_sun_shadow); none when the run
    /// does not read it or the scene has none yet.
    hpp::optional<terrain_sun_shadow::map> terrain_sun_shadow_;
    /// The sun terrain_sun_shadow_ is of (pipeline::scene_sun::entity).
    entt::entity terrain_sun_shadow_sun_{entt::null};
    /// Whether the run's lighting reads terrain_sun_shadow_ (the debug view reads it whenever it is there).
    bool is_terrain_sun_shadow_lit_ = false;
    /// Why a run that reads the map has none, as the debug view says it; null otherwise.
    const char* terrain_sun_shadow_absence_ = nullptr;
    /// The FOLIAGE variants' uniforms, and the G-buffer programs of foliage: the default fragment variant, and the
    /// "foliage" one that takes on the ground while the view has a ground map (its stand-in is the default surface).
    foliage_draw_uniforms foliage_uniforms_;
    geom_program geom_program_foliage_;
    geom_program geom_program_foliage_ground_;
    /// The view's ground map (render_foliage_ground), the targets the terrains are drawn into for it, and the pass that
    /// packs them into the map (foliage/fs_foliage_ground_pack.eshader).
    foliage_ground_map foliage_ground_;
    std::vector<gfx::texture::ptr> foliage_ground_targets_;
    gfx::texture::ptr foliage_ground_packed_texture_;
    gfx::frame_buffer::ptr foliage_ground_capture_;
    gfx::frame_buffer::ptr foliage_ground_packed_;
    /// Makes the ground map's targets once; false when the device could not.
    auto make_foliage_ground_targets() -> bool;
    std::unique_ptr<gpu_program> foliage_ground_pack_program_;
    gfx::program::uniform_ptr s_foliage_ground_color_;
    gfx::program::uniform_ptr s_foliage_ground_normal_;
    gfx::program::uniform_ptr s_foliage_ground_depth_;
    /// The terrains the ground map draws, chosen around the culling camera.
    std::vector<terrain_draw> terrain_ground_draws_;
    size_t terrain_ground_draw_count_ = 0;
    /// The impostors' quad, uniforms and samplers, their G-buffer program and their shadow programs by [linear][vsm].
    foliage_impostor_resources foliage_impostor_;
    std::unique_ptr<gpu_program> foliage_impostor_program_;
    /// The impostor's far form (foliage_lod_table::far_impostor_lod): the frame that weighs most, not a blend of three.
    std::unique_ptr<gpu_program> foliage_far_impostor_program_;
    std::array<std::array<std::unique_ptr<gpu_program>, 2>, 2> foliage_impostor_shadow_programs_;
    /// Draws the impostor of @p type that submit_foliage_buckets or submit_foliage_gpu_draws bound into the G-buffer
    /// @p pass binds, directly or as @p call's indirect draw.
    auto submit_foliage_impostor(gfx::render_pass& pass, const foliage_type_draw& type, bool is_far, const foliage_indirect_call* call)
        -> bool;
    /// Culls foliage on the GPU where the device can (render_feature::gpu_foliage_culling).
    foliage_gpu_culler foliage_culler_;
    /// Fills a camera's canopy volume, which GI's rays pass through (foliage_gi_canopy.h).
    foliage_gi_canopy_builder foliage_gi_canopy_;
    /// The run's Foliage components that enter GI, whatever its camera sees of them (collect_foliage).
    std::vector<foliage_gi_canopy_source> foliage_gi_canopy_sources_;
    /// Whether @p run fills a canopy volume: a camera run with GI.
    auto wants_foliage_gi_canopy(const run_context& run) -> bool;
    /// Brings the camera run's canopy volume up to date from its Foliage components while GI runs, and drops it while
    /// GI does not; after collect_foliage, before the lighting.
    void update_foliage_gi_canopy(const run_context& run);
    /// The canopy volume a camera run's GI reads (gi_canopy), or none.
    static auto find_foliage_gi_canopy(const gfx::render_view& rview) -> gi_canopy;
    /// The far canopy map a camera run's shells draw from, or null while the view keeps none.
    static auto find_foliage_far_canopy(const gfx::render_view& rview) -> const foliage_far_canopy_cache*;
    /// Fills a camera's far canopy map, which the shells over its terrains draw from (foliage_far_canopy.h).
    foliage_far_canopy_builder foliage_far_canopy_;
    /// The run's Foliage components with types in the far canopy, whatever its camera sees of them (collect_foliage).
    std::vector<foliage_far_canopy_source> foliage_far_canopy_sources_;
    /// The far canopy's shell's uniforms (foliage/foliage_far_canopy.sh) and its fragment shader.
    struct far_canopy_shell : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr s_far_canopy_color;
        gfx::program::uniform_ptr s_far_canopy_params;
        gfx::program::uniform_ptr u_far_canopy_map;
        gfx::program::uniform_ptr u_far_canopy_view;
        gfx::program::uniform_ptr u_far_canopy_dither;
        asset_handle<gfx::shader> fragment;
    };
    far_canopy_shell far_canopy_shell_;
    /// Whether @p run fills a far canopy map: a camera run that draws a terrain, where the far canopy runs.
    auto wants_foliage_far_canopy(const run_context& run) const -> bool;
    /// Brings the camera run's far canopy map up to date from its Foliage components, and drops it while the run wants
    /// none; after collect_foliage, before the G-buffer.
    void update_foliage_far_canopy(const run_context& run);
    /// Draws the far canopy's shell over each terrain the G-buffer @p pass of @p run draws, from the run's map: where
    /// the culling camera's plants have faded out.
    void submit_foliage_far_canopy(gfx::render_pass& pass, const run_context& run);
    /// Whether @p draw is culled on the GPU this frame: the culler is ready and nothing of it is hidden at run time.
    auto uses_gpu_foliage_cull(const foliage_view_draw& draw) const -> bool;
    /// Draws @p draw's CPU selection with @p how.
    void submit_cpu_foliage(const foliage_view_draw& draw, const foliage_bucket_submit& how);
    /// The impostor bake's second step (foliage/fs_foliage_impostor_bake.eshader) and the capture targets it reads.
    std::unique_ptr<gpu_program> impostor_bake_program_;
    gfx::program::uniform_ptr s_impostor_capture_color_;
    gfx::program::uniform_ptr s_impostor_capture_normal_;
    gfx::program::uniform_ptr s_impostor_capture_subsurface_;
    gfx::program::uniform_ptr s_impostor_capture_depth_;
    /// The run's Foliage components in view (collect_foliage) and the camera frame's casting ones: the lists keep
    /// their entries' memory (and their selections' scratch lists) between frames, the counts say how many are used.
    std::vector<std::unique_ptr<foliage_view_draw>> foliage_draws_;
    size_t foliage_draw_count_ = 0;
    std::vector<std::unique_ptr<foliage_view_draw>> foliage_shadow_draws_;
    std::vector<std::unique_ptr<foliage_shadow_caster>> foliage_shadow_casters_;
    size_t foliage_shadow_caster_count_ = 0;
    /// The run's terrains in view (collect_terrain) and the camera frame's casting terrains: the lists keep their
    /// entries' memory between frames, and the counts say how many this run or frame uses.
    std::vector<terrain_draw> terrain_draws_;
    size_t terrain_draw_count_ = 0;
    std::vector<terrain_draw> terrain_shadow_draws_;
    size_t terrain_shadow_draw_count_ = 0;
    std::vector<std::unique_ptr<terrain_shadow_caster>> terrain_shadow_casters_;
    size_t terrain_shadow_caster_count_ = 0;
    /// The render frame a scene last had a terrain in: the renderer lets its programs go when none had for a while.
    uint32_t terrain_seen_frame_ = 0;
    /// The terrain meshes blend into (bind_terrain_blend), and the terrain, registry and render frame it was made for.
    terrain_draw terrain_blend_draw_;
    const terrain_component* terrain_blend_terrain_ = nullptr;
    const entt::registry* terrain_blend_registry_ = nullptr;
    uint32_t terrain_blend_frame_ = 0;
    /// Where the mesh being drawn stands: its terrain, and the page of its tiles there, are the ones the blend nodes
    /// read. A batch takes its first instance's place. None for a draw without one: the camera's.
    hpp::optional<math::vec3> terrain_blend_point_;
    /// collect_translucent_gi_points' points, kept for the GI's frame; which of translucent_models_ draw their GI
    /// variants (1), with points or without; and its scratch lists.
    std::vector<math::vec4> translucent_gi_points_;
    std::vector<char> translucent_gi_marked_;
    std::vector<std::pair<float, size_t>> translucent_gi_order_;
    std::vector<math::vec4> translucent_gi_model_points_;
    /// The run's emitters that ask for the GI's light, the ones of them whose points fit, and the probes those mark
    /// together: emitters that overlap mark the same probes, which are counted once.
    std::vector<particle_gi_emitter> particle_gi_candidates_;
    std::vector<ps_soa::emitter_handle> particle_gi_marked_;
    gi_radiance_cache::volume_marks particle_gi_marks_;
    /// The front layer's traced reflections this run (run_gi_reflection_layer), with the roughness they end at; null
    /// when none ran.
    gfx::texture::ptr gi_front_reflection_;
    float gi_front_max_roughness_{0.0f};
    /// The GI this run traced, which lights its volumetric fog (run_gi_pass); none when the run has no GI.
    fog_pass::gi_lighting fog_gi_{};
    /// The translucent_models_ run_gi_reflection_layer draws, large enough in view (scratch).
    std::vector<size_t> gi_reflection_layer_models_;

    /// The casters of the light being rendered (gather_light_casters), and its scratch: those of them that may move, and
    /// what the models' index found.
    shadow::shadow_map_models_t shadow_light_casters_;
    shadow::shadow_map_models_t shadow_moving_casters_;
    spatial::slot_hits caster_hits_;
    /// The camera run's instanced sources the culling camera sees, and the ones casting shadows
    /// (gather_instance_sources).
    std::vector<const instanced_mesh_source*> instance_sources_;
    shadow::shadow_map_models_t instance_source_casters_;
    /// The G-buffer collected source instances this run: the instanced submits run whatever the batching setting.
    bool has_source_instances_{false};

public:

private:
    /// The screen-space AO the lighting combines with the material AO: the GI's short-range AO in
    /// GI views, else GTAO's texture, or ASSAO's when GTAO is off (visibility in alpha either
    /// way), white when none ran.
    struct screen_ao_inputs
    {
        gfx::texture::ptr texture;
        /// u_screen_ao: x = intensity, y = bent normal strength (GTAO only), z = multi-bounce of
        /// the screen term (GTAO's setting, on otherwise), w = 1 when the texture carries a bent normal.
        std::array<float, 4> params{};
        /// Cap of the albedo the multi-bounce fit uses (GI_SHORT_RANGE_AO_MAX_MULTIBOUNCE_ALBEDO for the
        /// short-range AO); 0 leaves it uncapped.
        float multi_bounce_albedo_cap = 0.0f;
    };
    auto get_screen_ao_inputs(gfx::render_view& rview) const -> screen_ao_inputs;

    /// The untraced reflection layer the lighting and the reflection debug views read: the GI's rough specular
    /// history where the GI reflections wrote this run (they composite nothing else under their traced layer),
    /// else @p pbuffer as the probe pass drew it, or as fade_in_rough_reflections left it while the GI fades in.
    struct probe_layer_inputs
    {
        gfx::texture::ptr texture;
        /// u_probe_layer_params (fs_pbr_lighting.sh): x = 1 for the rough specular history, y = its scale (the GI
        /// intensity), z = 1 when it exists.
        std::array<float, 4> params{};
    };
    auto get_probe_layer_inputs(gfx::render_view& rview, const gfx::texture::ptr& pbuffer) const -> probe_layer_inputs;

    /// After SSIL/SSR; copies G-buffer depth into @c PREV_DEPTH for next-frame reprojection.
    /// @p has_consumer false releases the texture instead: this pipeline is the sole owner of its
    /// lifetime, so it is dropped here rather than by whichever consumer happens to run first and
    /// notice it does not need it.
    void snapshot_prev_depth(gfx::render_view& rview, bool has_consumer);

    /// After TAA; copies the SCENE-REFERRED linear HDR target into @c PREV_SCENE_HDR for
    /// next frame's SSR trace and the GI screen traces. Deliberately pre-bloom/tonemap/UI:
    /// display-encoded values fed back into linear lighting would, with free-floating auto
    /// exposure, form a brightness feedback loop in dark scenes.
    /// @p has_consumer false releases the texture instead (the sole ownership of snapshot_prev_depth).
    void snapshot_prev_scene_color(gfx::render_view& rview,
                                   const gfx::frame_buffer::ptr& source,
                                   const camera& camera,
                                   bool has_consumer);

    /// The temporal-stability instrument over the finished image. Dispatches nothing unless a tool armed it.
    void run_temporal_probe_pass(const camera& camera,
                                 gfx::render_view& rview,
                                 const gfx::frame_buffer::ptr& output);

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
    int debug_pass_{-1};
    /// What the G-buffer's draws do to the stencil: nothing, but in a run that counts_surface_overdraw().
    uint32_t g_buffer_stencil_ = BGFX_STENCIL_NONE;
    /// See pipeline::set_debug_view_scale.
    float debug_view_scale_{1.0f};
    /// The position the global SDF clipmap centres on: the camera's, or the one it had when the
    /// freeze experiment bit was set (has_frozen_clipmap_camera_).
    math::vec3 clipmap_camera_{};
    bool has_frozen_clipmap_camera_{false};
    /**
     * @brief Updates this run's pre-exposure, the scene-color scale. Camera runs with HDR
     * output use the manual exposure (the CPU's share) times the adapted exposure the last frame
     * left on the GPU (the GPU's share, written here, 1 before the first); probe captures and LDR
     * runs render unscaled. The state is kept
     * PER RENDER VIEW (pre_exposure_state::view_key, the previous value for the history
     * corrections included) and read back through get_pre_exposure by every pass that writes
     * or reads scene lighting - never held on this object, which serves every view of its
     * camera (probe captures, thumbnails) in turn.
     */
    void update_pre_exposure(gfx::render_view& rview, const run_params& params);
    /// The s_pre_exposure sampler (pre_exposure.sh), created before every program (GL uniform order contract).
    gfx::program::uniform_ptr pre_exposure_sampler_;
    /// Whether this run produces the velocity buffer: a camera run with the velocity_pass step and a reader of the
    /// buffer, which is TAA, GTAO, SSR, SSIL or GI, the velocity debug view, or a temporal measurement in progress.
    auto is_velocity_wanted(const run_params& params) const -> bool;
    /// Velocity buffer production is active for the CURRENT run (is_velocity_wanted). Set per
    /// run by begin_velocity_recording; also excludes movers from static-mesh batching so
    /// their G-buffer depth matches the velocity pass raster (EQUAL).
    bool velocity_run_active_{false};
    /// is_skinned_batching_active() for the CURRENT run, decided once by the G-buffer pass so the velocity pass draws
    /// the skinned models the same way (EQUAL depth test).
    bool skinned_batching_run_{false};
    /// The run in progress, for what a pass does not take as a parameter: whether particle lights and mesh particles
    /// take part (camera runs only), the layers it draws and its scene.
    const run_context* current_run_{};
    /// has_camera_cut's answer for this run.
    hpp::optional<bool> camera_cut_;
    /// See get_skylight_params.
    skylight_frame_params skylight_params_;
    /// The GI reflections wrote RBUFFER and PBUFFER in this run (run_gi_pass), so RBUFFER needs no clear.
    bool gi_reflections_written_{false};
    /// RBUFFER was cleared in this run, for SSR to composite into or as the GI reflections' fallback.
    bool traced_reflections_cleared_{false};
    /// PBUFFER was cleared and drawn in this run (run_reflection_probe_pass).
    bool probe_layer_written_{false};
    /// Render frame of the last velocity pass that drew ANY mover (individual or batched),
    /// stamped by run_velocity_pass from what the G-buffer drew - the CPU-side signal for SSR's
    /// mover gate, held one temporal window by the consumer. Riding the pass's own models keeps
    /// the signal exactly as covered as the buffer it describes (off-screen movers are accepted as
    /// uncovered by design - no registry scan).
    uint64_t velocity_movers_frame_{~0ull};

};

} // namespace rendering
} // namespace unravel
