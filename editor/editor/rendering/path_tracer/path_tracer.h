#pragma once

#include "path_tracer_materials.h"

#include <engine/rendering/gpu_light_buffer.h>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/lit_image.h>
#include <engine/rendering/pipeline/passes/buffer_clear.h>
#include <engine/rendering/tracing/world_triangles.h>

#include <bgfx/bgfx.h>
#include <context/context.hpp>

#include <hpp/optional.hpp>

#include <array>
#include <cstdint>
#include <memory>

namespace unravel
{

/// How the path tracer spends its samples, and what the view shows of them.
struct path_tracer_settings
{
    /// The noise, in steps of an 8-bit display value, below which a pixel stops taking samples, so the samples go where
    /// the image is still noisy; 0 samples every pixel for as long as the tracer runs.
    float noise_threshold = 1.0f;
    /// The samples every pixel takes before its noise decides whether it takes more: 2 at least, the fewest a noise
    /// can be measured from.
    uint32_t min_samples = 64;
    /// Shows each pixel's samples, as a share of the most a pixel has, in place of its light.
    bool shows_samples = false;

    /// These settings with each value in its range: no negative threshold, a minimum of 2 samples at least.
    auto get_valid() const -> path_tracer_settings;
};

/**
 * @brief The editor's reference path tracer: a progressive GPU path tracer of a camera's view of a scene, shown in
 *        place of the view's lit image (view_render_params::replace_lit_image).
 *
 * A pass of the image traces waves of paths, bounce by bounce, and adds what each gathered to its pixel's sums: one
 * path for each active pixel, or, once few pixels are active, several, so the fixed cost of a pass is shared by more
 * samples (get_wave_samples). Every pixel is active until it has the settings' minimum of samples; from then on, the
 * pixels are measured again every so often (list_active_pixels), and a pixel whose noise, and whose neighbours', has
 * fallen below the threshold takes no more samples. Once no pixel is active, the tracer traces nothing until the image
 * starts over or the settings change. A bounce traces the rays of the paths still going, sorts their hits by material,
 * lets each material write its own hits in the G-buffer's encoding into a target of one pixel per hit
 * (path_tracer_materials), and shades them (cs_pt_shade.eshader): the surface's light, one light sampled with a shadow
 * ray, and the path's next ray, or the sky the view's environment light comes from where a ray escapes. A path goes on through a surface as the raster
 * blends it: through a pixel the surface clips (an Opacity Mask, a Discard node, a Dithered surface's alpha), and
 * through the translucency pass's surfaces by their Blend Mode and Opacity. Shadow rays pass the surfaces that cast
 * no shadow in the raster; one that meets a surface whose material decides waits for that material to be drawn at the
 * hit, in rounds (pt_shadow_rounds), and goes on where the surface lets it through.
 *
 * The work of a pass is a list of steps, one view each (trace_wave_step). A frame runs whole passes, as many as keep
 * the GPU's frame time within a budget, and stops between steps, or between the draws of one, when its draws and
 * dispatches would pass a budget of their own: a scene of very many materials then takes a pass over several
 * frames. The image shown is each pixel's mean, pre-exposed as the lit image is, so exposure, bloom and the tone curve
 * apply as they do to the raster. A scene too large for the GPU is traced with less detail (world_triangles), which
 * get_scene tells. The sums start over when the camera, the image's size, the scene, its lights, the
 * sky, a material's shader, values or textures, or a kernel changes. Until every mesh of the scene is built and every
 * material's shader compiled, the view keeps its lit image. Kernels and buffers:
 * editor_data/data/shaders/path_tracer/pt_common.sh.
 */
class path_tracer
{
public:
    path_tracer() = default;
    ~path_tracer();
    path_tracer(const path_tracer&) = delete;
    auto operator=(const path_tracer&) -> path_tracer& = delete;

    /// Loads the kernels and the compose program; false when one failed to load.
    auto init(rtti::context& ctx) -> bool;

    /**
     * @brief Traces the next samples of @p lit's view and returns the path traced image, the size and format of
     *        lit.color; null while there is nothing to show yet, which keeps the lit image.
     */
    auto render(rtti::context& ctx, const rendering::lit_image& lit) -> gfx::frame_buffer::ptr;

    /// The samples the pixels that never stopped have: the most a pixel has.
    auto get_samples_per_pixel() const -> uint32_t;

    /// The share of the pixels that still take samples, as the last count the GPU sent back found it.
    auto get_active_share() const -> float;

    /// True once no pixel takes more samples: the image traces nothing more until it starts over.
    auto is_converged() const -> bool;

    /// Sets how the tracer spends its samples (as path_tracer_settings::get_valid has them); a change of the threshold or
    /// of the minimum measures the pixels again before the next pass.
    void set_settings(const path_tracer_settings& settings);

    /**
     * @brief Sets the share of the view, from its left edge, that shows the path traced image, 0 to 1; the lit image
     *        shows right of it, through the same exposure and post-processing. The samples stay.
     */
    void set_traced_share(float share);

    /// True while meshes of the scene build or materials' shaders compile: the view keeps its lit image meanwhile.
    auto is_preparing() const -> bool;

    /// The scene as it is traced, for its progress.
    auto get_scene() const -> const world_triangles&;

    /// The materials' shaders, for their progress.
    auto get_materials() const -> const path_tracer_materials&;

private:
    /// What the image depends on: a change starts it over.
    struct trace_key
    {
        math::mat4 clip_to_view{1.0f};
        math::vec3 camera_position{0.0f};
        uint32_t width = 0;
        uint32_t height = 0;
        /// The revisions of the scene, of the materials' slots and of the light records.
        uint64_t scene_revision = 0;
        uint64_t materials_revision = 0;
        uint64_t lights_revision = 0;
        rendering::sky_radiance sky{};
        /// The kernels' rebuilds (get_kernels_key): a reloaded shader starts the image over.
        std::size_t kernels = 0;

        auto operator==(const trace_key& other) const -> bool = default;
    };

    /// What the sky map (pt_sky_map.sh) was built from: the sky, and the kernels' rebuilds. The map only says where to
    /// draw the sky's directions, read alike by the draws and the weights, so one out of date (a cubemap whose mips
    /// stream in) slows the image down but never changes it.
    struct sky_map_key
    {
        rendering::sky_radiance sky{};
        std::size_t kernels = 0;

        auto operator==(const sky_map_key& other) const -> bool = default;
    };

    /// A wave: the paths of the active pixels from first on, samples each, in room for paths of them.
    struct wave
    {
        uint32_t first = 0;
        uint32_t paths = 0;
        uint32_t samples = 1;
    };

    /// Where the tracing of the current pass stands: its wave, the step of the wave, and the draws of that step done
    /// in an earlier frame.
    struct cursor
    {
        uint32_t wave = 0;
        uint32_t step = 0;
        uint32_t draw = 0;

        auto operator==(const cursor& other) const -> bool = default;
    };

    /// A count of the active pixels on its way back to the CPU, with what it counted: the samples at its measure, and
    /// the settings and image it was measured under (epoch_).
    struct active_count
    {
        uint32_t pixels = 0;
        uint32_t samples = 0;
        uint32_t epoch = 0;
    };

    /// What the counts' readbacks hand over: how many are on their way, and the last that arrived. Shared with the
    /// readbacks, which land in a later frame, after the tracer is gone if it went first.
    struct active_counts
    {
        uint32_t pending = 0;
        hpp::optional<active_count> landed;
    };

    /// A step of a wave (get_step): the camera's rays, or the shade of a bounce's hits or the resolve of one of its
    /// shadow rounds, with what the next step's draws need.
    struct wave_step
    {
        /// The wave's first step: the camera's rays.
        bool is_camera = false;
        uint32_t bounce = 0;
        /// The shadow round the step traces: 0 for the step that shades the bounce's hits and casts their shadow
        /// rays; a later one resolves the round before's first.
        uint32_t round = 0;
        /// Whether the step ends its bounce: its round is the bounce's last, and the next bounce's rays follow it, or
        /// the wave's sums after the last bounce.
        bool ends_bounce = false;
        /// What the step's draws shade; nothing for the wave's last step.
        hpp::optional<path_tracer_draw_set> draws;
        /// The step's view, as the profiler shows it.
        const char* name = "";
    };

    /// What a kernel reads and writes beside the wave: the bounce, the step of it (0 for the paths' rays, 1 + the
    /// round for shadow rays), and the queues it reads and writes (pt_common.sh's PT_QUEUE_*).
    struct pass_layout
    {
        uint32_t bounce = 0;
        uint32_t step = 0;
        uint32_t queue_in = 0;
        uint32_t queue_out = 0;
    };

    struct kernel : uniforms_cache
    {
        void cache_uniforms();
        auto get_programs() const -> std::array<gpu_program*, 14>;

        gfx::program::uniform_ptr u_pt_frame;
        gfx::program::uniform_ptr u_pt_bounce;
        gfx::program::uniform_ptr u_pt_layout;
        gfx::program::uniform_ptr u_pt_camera_position;
        gfx::program::uniform_ptr u_pt_clip_to_view;
        gfx::program::uniform_ptr u_pre_exposure;
        gfx::program::uniform_ptr u_pt_compose;
        gfx::program::uniform_ptr u_pt_adapt;
        gfx::program::uniform_ptr s_pt_lit;
        gfx::program::uniform_ptr s_pt_hit_color;
        gfx::program::uniform_ptr s_pt_hit_normal;
        gfx::program::uniform_ptr s_pt_hit_emissive;
        gfx::program::uniform_ptr u_gpu_light_params;
        rendering::sky_radiance_uniforms sky;
        std::unique_ptr<gpu_program> raygen;
        std::unique_ptr<gpu_program> trace;
        std::unique_ptr<gpu_program> trace_shadows;
        std::unique_ptr<gpu_program> sort;
        std::unique_ptr<gpu_program> hit_records;
        std::unique_ptr<gpu_program> shade;
        std::unique_ptr<gpu_program> shadow_resolve;
        std::unique_ptr<gpu_program> queue_args;
        std::unique_ptr<gpu_program> resolve;
        std::unique_ptr<gpu_program> sky_map;
        std::unique_ptr<gpu_program> sky_map_top;
        std::unique_ptr<gpu_program> adapt;
        std::unique_ptr<gpu_program> adapt_count;
        std::unique_ptr<gpu_program> compose;
    };

    auto prepare_buffers(uint32_t pixel_count, uint32_t buckets) -> bool;
    void prepare_wave_buffers(uint32_t wave_paths, uint32_t bucket_capacity);
    auto begin_programs() -> bool;
    auto get_kernels_key() const -> std::size_t;
    void set_pass_uniforms(const wave& paths, const pass_layout& layout) const;
    void bind_queues() const;
    void bind_trace_buffers() const;
    void pace_passes();
    void build_sky_map(uint16_t view_id, const rendering::sky_radiance& sky) const;
    void trace_frame(const rendering::lit_image& lit);
    void begin_pass(const rendering::lit_image& lit);
    auto needs_measure() const -> bool;
    void list_active_pixels(uint16_t view_id, const rendering::lit_image& lit);
    void read_back_active_pixels(uint16_t view_id);
    void take_active_pixels();
    auto get_wave_samples() const -> uint32_t;
    auto get_wave(uint32_t index) const -> wave;
    auto get_wave_count() const -> uint32_t;
    auto get_buckets() const -> uint32_t;
    auto get_shadow_rounds() const -> uint32_t;
    auto get_record_stride() const -> uint32_t;
    auto get_bounce_steps() const -> uint32_t;
    auto get_wave_steps() const -> uint32_t;
    auto get_step(uint32_t step) const -> wave_step;
    auto get_step_draws(uint32_t step) const -> uint32_t;
    void trace_wave_step(const cursor& at, uint32_t draws, const rendering::sky_radiance& sky) const;
    void run_step_kernels(uint16_t view_id,
                          const wave& paths,
                          const wave_step& step,
                          const gfx::frame_buffer& surfaces,
                          const rendering::sky_radiance& sky) const;
    void start_paths(uint16_t view_id, const wave& paths) const;
    void trace_paths(uint16_t view_id, const wave& paths, uint32_t bounce) const;
    void trace_shadows(uint16_t view_id, const wave& paths, uint32_t bounce, uint32_t pending_queue) const;
    void sort_hits(uint16_t view_id, const wave& paths, const pass_layout& layout) const;
    void write_hit_records(uint16_t view_id, const wave& paths, const pass_layout& layout) const;
    void shade_hits(uint16_t view_id,
                    const wave& paths,
                    uint32_t bounce,
                    const gfx::frame_buffer& surfaces,
                    const rendering::sky_radiance& sky) const;
    void resolve_shadows(uint16_t view_id,
                         const wave& paths,
                         uint32_t bounce,
                         uint32_t round,
                         uint32_t pending_queue,
                         const gfx::frame_buffer& surfaces) const;
    void set_queue_args(uint16_t view_id, const wave& paths, uint32_t paths_queue) const;
    void resolve_paths(uint16_t view_id, const wave& paths) const;
    auto compose(const rendering::lit_image& lit) -> gfx::frame_buffer::ptr;

    world_triangles scene_;
    path_tracer_materials materials_;
    kernel kernel_;
    buffer_clear clear_;
    /// The scene's lights at their direct intensity.
    gpu_light_buffer lights_;

    bgfx::DynamicIndexBufferHandle paths_{bgfx::kInvalidHandle};
    bgfx::DynamicIndexBufferHandle hits_{bgfx::kInvalidHandle};
    bgfx::DynamicIndexBufferHandle sums_{bgfx::kInvalidHandle};
    /// The pixels the samples trace (PT_ACTIVE_* of pt_common.sh).
    bgfx::DynamicIndexBufferHandle active_{bgfx::kInvalidHandle};
    bgfx::DynamicIndexBufferHandle queues_{bgfx::kInvalidHandle};
    bgfx::DynamicIndexBufferHandle control_{bgfx::kInvalidHandle};
    bgfx::IndirectBufferHandle args_{bgfx::kInvalidHandle};
    /// The hit records of every place of the sorted order, then each bucket's range (material_graph/mg_path_hit.sh).
    bgfx::DynamicIndexBufferHandle records_{bgfx::kInvalidHandle};
    /// The hits' surfaces in the G-buffer's encoding, a pixel per sorted place: two, which the steps' draws take in
    /// turn, so a step's kernels read the surfaces the step before it drew while its own draws write the other.
    std::array<gfx::frame_buffer::ptr, 2> hit_targets_;
    /// Where the sky's light comes from, which the light samples draw directions from (pt_sky_map.sh), and what it was
    /// built from.
    bgfx::DynamicVertexBufferHandle sky_map_{bgfx::kInvalidHandle};
    hpp::optional<sky_map_key> mapped_sky_;
    /// Pixels the sums are made for, paths the wave's buffers are made for, and buckets the control buffer and the
    /// records have room for.
    uint32_t buffer_pixels_ = 0;
    uint32_t buffer_wave_paths_ = 0;
    uint32_t bucket_capacity_ = 0;

    /// What the sums were traced with.
    trace_key traced_{};
    /// The camera's view matrix: what graphs read the camera's direction from.
    math::mat4 view_matrix_{1.0f};
    /// The most samples a pixel has, and where the next pass stands.
    uint32_t samples_ = 0;
    cursor cursor_{};
    path_tracer_settings settings_{};
    /// The samples at which the pixels are measured again, and whether the settings changed since the last measure.
    uint32_t next_measure_samples_ = 0;
    bool must_measure_ = false;
    /// The active pixels as the last count sent back found them (every pixel until one arrives), and as the current
    /// pass takes them: its waves and their samples follow from it.
    uint32_t active_pixels_ = 0;
    uint32_t pass_pixels_ = 0;
    /// The image the count kernel writes the active pixels' count into, the counts on their way back, and the epoch of
    /// the settings and the image, one more at each start over or change of the settings: a count of an earlier epoch
    /// is stale.
    gfx::texture::ptr active_count_image_;
    std::shared_ptr<active_counts> counts_ = std::make_shared<active_counts>();
    uint32_t epoch_ = 0;
    /// The share of the view that shows the path traced image (set_traced_share).
    float traced_share_ = 1.0f;
    /// Passes a frame traces (pace_passes), and frames since that last changed.
    uint32_t frame_passes_ = 1;
    uint32_t frames_since_pacing_ = 0;
};

} // namespace unravel
