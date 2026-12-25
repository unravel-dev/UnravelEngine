#include "path_tracer.h"

#include <engine/assets/asset_manager.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/material_graph/material_graph_compiler.h>
#include <engine/rendering/pipeline/passes/pass_helpers.h>

#include <base/hash.hpp>
#include <graphics/graphics.h>
#include <graphics/render_pass.h>
#include <graphics/render_view.h>
#include <graphics/utils/bgfx_utils.h>
#include <logging/logging.h>

#include <algorithm>
#include <array>
#include <cstring>

namespace unravel
{
namespace
{

/// Threads of a kernel's group (PT_GROUP_SIZE of pt_common.sh).
constexpr uint32_t pt_group_size = 64;
/// Words a path's state takes (PT_PATH_WORDS), a hit (PT_HIT_WORDS) and a pixel's sums (PT_SUM_WORDS).
constexpr uint32_t pt_path_words = 29;
constexpr uint32_t pt_hit_words = 4;
constexpr uint32_t pt_sum_words = 7;
/// Where the active pixels' list starts, after their count (PT_ACTIVE_LIST).
constexpr uint32_t pt_active_list = 1;
/// The fewest samples a measure of the active pixels can be taken from (path_tracer_settings::min_samples).
constexpr uint32_t pt_min_measured_samples = 2;
/// The queues (PT_QUEUE_*), and the queue number that stands for none (PT_NO_QUEUE).
constexpr uint32_t pt_queue_paths_a = 0;
constexpr uint32_t pt_queue_paths_b = 1;
constexpr uint32_t pt_queue_shadows = 3;
constexpr uint32_t pt_queue_pending_a = 4;
constexpr uint32_t pt_queue_pending_b = 5;
constexpr uint32_t pt_queues = 6;
constexpr uint32_t pt_no_queue = pt_queues;
/// The indirect dispatches (PT_ARGS_*).
constexpr uint32_t pt_args_rays = 0;
constexpr uint32_t pt_args_sorted = 1;
constexpr uint32_t pt_args_shadows = 2;
constexpr uint32_t pt_args_count = 3;
/// The most paths a wave traces: the memory a wave's paths take stays bounded at any image size.
constexpr uint32_t pt_max_wave_paths = 1u << 21;
/// The GPU time of a frame, in milliseconds, past which a frame traces fewer passes, and the share of it below which
/// it traces more (pace_passes): a pass's step is a large share of a frame, so the two are apart.
constexpr double pt_frame_gpu_budget_ms = 12.0;
constexpr double pt_frame_gpu_low_share = 0.75;
/// The draws and dispatches a frame's tracing submits at most: the frame stays within what bgfx takes beside the
/// editor's own, and the materials' draws cost the CPU a bounded time.
constexpr uint32_t pt_frame_items = 24576;
/// The dispatches a step takes at most (run_step_kernels): the shade of a bounce whose one shadow round ends it.
constexpr uint32_t pt_step_dispatches = 6;
/// The views a frame leaves the rest of the editor when it stops tracing.
constexpr uint32_t pt_min_passes_left = 256;
/// Frames between two changes of the passes a frame traces: the GPU's frame time arrives a few frames late.
constexpr uint32_t pt_pacing_frames = 4;
/// The fewest samples between two measures of the active pixels, and the share of the samples so far they wait at
/// least: a pixel's noise falls with the square root of its samples, so later measures come further apart.
constexpr uint32_t pt_measure_min_interval = 8;
constexpr uint32_t pt_measure_interval_share = 8;
/// The most paths a wave traces of each of its pixels: no more than the samples between two measures, so a pixel takes
/// no more than a measure's worth past the one that would stop it.
constexpr uint32_t pt_max_wave_samples = pt_measure_min_interval;
/// The surfaces a path meets at most.
constexpr uint32_t pt_max_bounces = 8;
/// The rounds a shadow ray is traced in at most: it passes at most one fewer surfaces whose materials decide, and one it
/// meets in the last round stops it.
constexpr uint32_t pt_shadow_rounds = 8;
/// Where the kernels bind the scene (pt_scene.sh), the paths, the hits, the sums, the queues, the control words and the
/// indirect dispatches (PT_*_STAGE of pt_common.sh).
constexpr uint8_t pt_scene_stage = 0;
constexpr uint8_t pt_paths_stage = 4;
constexpr uint8_t pt_hits_stage = 5;
constexpr uint8_t pt_sums_stage = 6;
constexpr uint8_t pt_active_stage = 7;
constexpr uint8_t pt_queues_stage = 13;
constexpr uint8_t pt_control_stage = 14;
constexpr uint8_t pt_args_stage = 15;
/// Where the shade kernel reads the lights (gi/gpu_lights.sh), the hits' surfaces, and the sky's cubemap and cloud
/// shadow map (irradiance/sky_radiance.sh).
constexpr uint8_t pt_lights_stage = 6;
constexpr uint8_t pt_hit_color_stage = 8;
constexpr uint8_t pt_hit_normal_stage = 9;
constexpr uint8_t pt_hit_emissive_stage = 10;
constexpr uint8_t pt_sky_environment_stage = 11;
constexpr uint8_t pt_sky_cloud_stage = 12;
/// Where the sky map's kernels and the shade kernel bind the map (PT_SKY_MAP_STAGE of pt_sky_map.sh), its levels
/// (PT_SKY_MAP_LEVELS), and the texels a group of the kernel that writes its finest levels takes (PT_SKY_MAP_GROUP of
/// cs_pt_sky_map.eshader).
constexpr uint8_t pt_sky_map_stage = 15;
constexpr uint32_t pt_sky_map_levels = 8;
constexpr uint32_t pt_sky_map_group = 256;
/// The texels of the finest level, the groups that write them, and the vec4 of the levels (PT_SKY_MAP_TOTAL).
constexpr uint32_t pt_sky_map_texels = 1u << (2u * pt_sky_map_levels);
constexpr uint32_t pt_sky_map_groups = pt_sky_map_texels / pt_sky_map_group;
constexpr uint32_t pt_sky_map_total = (pt_sky_map_texels - 1u) / 3u;
/// The map's vec4: its levels', the whole map's sum, then the sums each group decides from (PT_SKY_MAP_MOMENTS).
constexpr uint32_t pt_sky_map_vec4s = pt_sky_map_total + 1u + pt_sky_map_groups;
/// Where fs_pt_compose reads the lit image and the sums.
constexpr uint8_t pt_compose_lit_stage = 0;
constexpr uint8_t pt_compose_sums_stage = 1;
/// Where cs_pt_adapt reads the lit image, and where its count variant writes the active pixels' count.
constexpr uint8_t pt_adapt_lit_stage = 0;
constexpr uint8_t pt_adapt_count_stage = 0;

/**
 * @brief Rows of the hits' target for waves of @p wave_paths paths: a whole number of the 2x2 pixel quads a GPU
 * shades, so every pixel the materials' draws run, a quad's helpers included, has a record (pixel shaders never read a
 * buffer past its end: some drivers lose the device on it).
 */
auto pt_get_hit_target_rows(uint32_t wave_paths) -> uint32_t
{
    const uint32_t rows = (wave_paths + material_graph_path_hit::target_width - 1) / material_graph_path_hit::target_width;
    return (rows + 1u) & ~1u;
}

/// The queue of the paths bounce @p bounce traces: the two take turns.
auto pt_get_paths_queue(uint32_t bounce) -> uint32_t
{
    return bounce % 2 == 0 ? pt_queue_paths_a : pt_queue_paths_b;
}

/// The queue the paths still going after bounce @p bounce go into; none after the last.
auto pt_get_next_paths_queue(uint32_t bounce) -> uint32_t
{
    return bounce + 1 < pt_max_bounces ? pt_get_paths_queue(bounce + 1) : pt_no_queue;
}

/// The queue of the shadow rays round @p round stopped at surfaces whose materials decide: the two take turns.
auto pt_get_pending_queue(uint32_t round) -> uint32_t
{
    return round % 2 == 0 ? pt_queue_pending_a : pt_queue_pending_b;
}

/// Buckets the control words and the records have room for: a power of two, so a scene that gains a material seldom
/// makes them again.
auto pt_get_bucket_capacity(uint32_t buckets) -> uint32_t
{
    uint32_t capacity = 64;
    while(capacity < buckets)
    {
        capacity *= 2;
    }
    return capacity;
}

auto pt_load_kernel(asset_manager& am, const char* name, const std::string& variant = gfx::shader::DEFAULT_VARIANT)
    -> std::unique_ptr<gpu_program>
{
    auto shader = am.get_asset<gfx::shader>(std::string("editor:/data/shaders/path_tracer/") + name);
    return std::make_unique<gpu_program>(shader, variant);
}

/// A target of the hits' surfaces, @p rows rows of material_graph_path_hit::target_width places, read texel by texel.
auto pt_create_hit_texture(uint32_t rows, bgfx::TextureFormat::Enum format, uint64_t flags = 0) -> gfx::texture::ptr
{
    return std::make_shared<gfx::texture>(uint16_t(material_graph_path_hit::target_width),
                                          uint16_t(rows),
                                          false,
                                          1,
                                          format,
                                          flags | BGFX_TEXTURE_RT | BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP);
}

/// The hits' target of @p rows rows: the G-buffer's four surface targets, as the raster's (create_or_resize_g_buffer),
/// the base colour stored sRGB-encoded, normals and emission in half floats.
auto pt_create_hit_target(uint32_t rows) -> gfx::frame_buffer::ptr
{
    auto target = std::make_shared<gfx::frame_buffer>();
    target->populate({pt_create_hit_texture(rows, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_SRGB),
                      pt_create_hit_texture(rows, bgfx::TextureFormat::RGBA16F),
                      pt_create_hit_texture(rows, bgfx::TextureFormat::RGBA16F),
                      pt_create_hit_texture(rows, bgfx::TextureFormat::RGBA8)});
    return target;
}

} // namespace

auto path_tracer_settings::get_valid() const -> path_tracer_settings
{
    auto valid = *this;
    valid.noise_threshold = std::max(noise_threshold, 0.0f);
    valid.min_samples = std::max(min_samples, pt_min_measured_samples);
    return valid;
}

void path_tracer::kernel::cache_uniforms()
{
    cache_uniform(nullptr, u_pt_frame, "u_pt_frame", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_pt_bounce, "u_pt_bounce", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_pt_layout, "u_pt_layout", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_pt_camera_position, "u_pt_camera_position", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_pt_clip_to_view, "u_pt_clip_to_view", bgfx::UniformType::Mat4);
    cache_uniform(nullptr, u_pre_exposure, "u_pre_exposure", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_pt_compose, "u_pt_compose", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_pt_adapt, "u_pt_adapt", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, s_pt_lit, "s_pt_lit", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_pt_hit_color, "s_pt_hit_color", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_pt_hit_normal, "s_pt_hit_normal", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_pt_hit_emissive, "s_pt_hit_emissive", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, u_gpu_light_params, "u_gpu_light_params", bgfx::UniformType::Vec4);
    sky.cache_uniforms();
}

/// Every program the tracer runs, the compose included.
auto path_tracer::kernel::get_programs() const -> std::array<gpu_program*, 14>
{
    return {raygen.get(),
            trace.get(),
            trace_shadows.get(),
            sort.get(),
            hit_records.get(),
            shade.get(),
            shadow_resolve.get(),
            queue_args.get(),
            resolve.get(),
            sky_map.get(),
            sky_map_top.get(),
            adapt.get(),
            adapt_count.get(),
            compose.get()};
}

path_tracer::~path_tracer()
{
    gpu_resource::destroy_handle(paths_);
    gpu_resource::destroy_handle(hits_);
    gpu_resource::destroy_handle(sums_);
    gpu_resource::destroy_handle(active_);
    gpu_resource::destroy_handle(queues_);
    gpu_resource::destroy_handle(control_);
    gpu_resource::destroy_handle(args_);
    gpu_resource::destroy_handle(records_);
    gpu_resource::destroy_handle(sky_map_);
}

auto path_tracer::init(rtti::context& ctx) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time. The materials register
    // the records' uniform, which the kernels read too.
    kernel_.cache_uniforms();
    const bool are_materials_loaded = materials_.init(ctx);
    const auto quad_shader = am.get_asset<gfx::shader>("engine:/data/shaders/vs_clip_quad.eshader");
    kernel_.raygen = pt_load_kernel(am, "cs_pt_raygen.eshader");
    kernel_.trace = pt_load_kernel(am, "cs_pt_trace.eshader");
    kernel_.trace_shadows = pt_load_kernel(am, "cs_pt_trace.eshader", "shadow");
    kernel_.sort = pt_load_kernel(am, "cs_pt_sort.eshader");
    kernel_.hit_records = pt_load_kernel(am, "cs_pt_hit_records.eshader");
    kernel_.shade = pt_load_kernel(am, "cs_pt_shade.eshader");
    kernel_.shadow_resolve = pt_load_kernel(am, "cs_pt_trace.eshader", "shadow_resolve");
    kernel_.queue_args = pt_load_kernel(am, "cs_pt_args.eshader");
    kernel_.resolve = pt_load_kernel(am, "cs_pt_resolve.eshader");
    kernel_.sky_map = pt_load_kernel(am, "cs_pt_sky_map.eshader");
    kernel_.sky_map_top = pt_load_kernel(am, "cs_pt_sky_map.eshader", "top");
    kernel_.adapt = pt_load_kernel(am, "cs_pt_adapt.eshader");
    kernel_.adapt_count = pt_load_kernel(am, "cs_pt_adapt.eshader", "count");
    active_count_image_ = std::make_shared<gfx::texture>(uint16_t(1),
                                                         uint16_t(1),
                                                         false,
                                                         1,
                                                         bgfx::TextureFormat::R32U,
                                                         BGFX_TEXTURE_COMPUTE_WRITE | BGFX_SAMPLER_POINT);
    sky_map_ = bgfx::createDynamicVertexBuffer(pt_sky_map_vec4s,
                                               gpu_resource::get_vec4_layout(),
                                               BGFX_BUFFER_COMPUTE_READ_WRITE);
    kernel_.compose = std::make_unique<gpu_program>(quad_shader,
                                                    "window",
                                                    am.get_asset<gfx::shader>(
                                                        "editor:/data/shaders/path_tracer/fs_pt_compose.eshader"));
    const auto programs = kernel_.get_programs();
    const bool are_kernels_loaded = std::all_of(programs.begin(),
                                                programs.end(),
                                                [](const gpu_program* program)
                                                {
                                                    return program->is_valid();
                                                });
    const bool is_loaded = are_materials_loaded && clear_.init(ctx) && lights_.init() && are_kernels_loaded;
    if(!is_loaded)
    {
        APPLOG_WARNING("The path tracer's shaders failed to load, so the view keeps its rendered image.");
    }
    return is_loaded;
}

auto path_tracer::get_samples_per_pixel() const -> uint32_t
{
    return samples_;
}

auto path_tracer::get_active_share() const -> float
{
    return buffer_pixels_ > 0 ? float(active_pixels_) / float(buffer_pixels_) : 1.0f;
}

auto path_tracer::is_converged() const -> bool
{
    return buffer_pixels_ > 0 && active_pixels_ == 0;
}

void path_tracer::set_settings(const path_tracer_settings& settings)
{
    const auto valid = settings.get_valid();
    const bool measures_again = valid.noise_threshold != settings_.noise_threshold ||
                                valid.min_samples != settings_.min_samples;
    settings_ = valid;
    if(measures_again)
    {
        // Every pixel may sample again until the new measure's count arrives.
        must_measure_ = true;
        active_pixels_ = buffer_pixels_;
        ++epoch_;
    }
}

void path_tracer::set_traced_share(float share)
{
    traced_share_ = std::clamp(share, 0.0f, 1.0f);
}

auto path_tracer::is_preparing() const -> bool
{
    return !scene_.is_ready() || materials_.get_compiling_count() > 0;
}

auto path_tracer::get_scene() const -> const world_triangles&
{
    return scene_;
}

auto path_tracer::get_materials() const -> const path_tracer_materials&
{
    return materials_;
}

/// Makes the buffers for an image of @p pixel_count pixels whose hits sort into @p buckets; true when they are new,
/// which starts the sums over.
auto path_tracer::prepare_buffers(uint32_t pixel_count, uint32_t buckets) -> bool
{
    const uint32_t wave_paths = std::min(pixel_count, pt_max_wave_paths);
    const uint32_t capacity = pt_get_bucket_capacity(buckets);
    const bool has_new_waves = buffer_wave_paths_ != wave_paths || bucket_capacity_ != capacity || !hit_targets_[0];
    if(has_new_waves)
    {
        prepare_wave_buffers(wave_paths, capacity);
    }
    if(buffer_pixels_ == pixel_count && bgfx::isValid(sums_))
    {
        return has_new_waves;
    }
    gpu_resource::destroy_handle(sums_);
    gpu_resource::destroy_handle(active_);
    sums_ = gpu_resource::make_uint_buffer(pixel_count * pt_sum_words);
    active_ = gpu_resource::make_uint_buffer(pt_active_list + pixel_count);
    buffer_pixels_ = pixel_count;
    return true;
}

/**
 * @brief Makes the buffers of waves of @p wave_paths paths whose hits sort into up to @p bucket_capacity buckets: their
 * paths, hits, queues, control words, hit records with the buckets' ranges, and the two hits' targets.
 */
void path_tracer::prepare_wave_buffers(uint32_t wave_paths, uint32_t bucket_capacity)
{
    const uint32_t rows = pt_get_hit_target_rows(wave_paths);
    const uint32_t record_stride = rows * material_graph_path_hit::target_width;
    gpu_resource::destroy_handle(paths_);
    gpu_resource::destroy_handle(hits_);
    gpu_resource::destroy_handle(queues_);
    gpu_resource::destroy_handle(control_);
    gpu_resource::destroy_handle(records_);
    paths_ = gpu_resource::make_uint_buffer(wave_paths * pt_path_words);
    hits_ = gpu_resource::make_uint_buffer(wave_paths * pt_hit_words);
    queues_ = gpu_resource::make_uint_buffer(wave_paths * pt_queues);
    // The queues' lengths, then each bucket's count and next place.
    control_ = gpu_resource::make_uint_buffer(pt_queues + 2 * bucket_capacity);
    records_ = gpu_resource::make_uint_buffer(record_stride * material_graph_path_hit::record_words +
                                              bucket_capacity * material_graph_path_hit::range_words);
    if(!bgfx::isValid(args_))
    {
        args_ = bgfx::createIndirectBuffer(pt_args_count);
    }
    for(auto& target : hit_targets_)
    {
        target = pt_create_hit_target(rows);
    }
    buffer_wave_paths_ = wave_paths;
    bucket_capacity_ = bucket_capacity;
}

auto path_tracer::begin_programs() -> bool
{
    const auto programs = kernel_.get_programs();
    return clear_.begin() && materials_.begin() && std::all_of(programs.begin(),
                                                               programs.end(),
                                                               [](gpu_program* program)
                                                               {
                                                                   return program->begin();
                                                               });
}

/// A hash of the programs' revisions: a reloaded kernel counts one more rebuild.
auto path_tracer::get_kernels_key() const -> std::size_t
{
    std::size_t key = 0;
    for(const auto* program : kernel_.get_programs())
    {
        utils::hash_combine(key, program->get_revision());
    }
    return key;
}

/// The uniforms every kernel reads (pt_common.sh, mg_path_hit.sh): the wave, @p layout and the buffers' layout.
void path_tracer::set_pass_uniforms(const wave& paths, const pass_layout& layout) const
{
    const math::vec4 frame(float(traced_.width), float(traced_.height), float(paths.first), float(paths.paths));
    const math::vec4 bounce(float(layout.bounce), float(layout.step), float(get_buckets()), float(paths.samples));
    const math::vec4 queues(float(buffer_wave_paths_), float(layout.queue_in), float(layout.queue_out), float(bucket_capacity_));
    gfx::set_uniform(kernel_.u_pt_frame, frame);
    gfx::set_uniform(kernel_.u_pt_bounce, bounce);
    gfx::set_uniform(kernel_.u_pt_layout, queues);
    materials_.set_records_uniform(get_record_stride());
}

/// Binds the queues and the control words, which the kernels that read or fill a queue take.
void path_tracer::bind_queues() const
{
    bgfx::setBuffer(pt_queues_stage, queues_, bgfx::Access::ReadWrite);
    bgfx::setBuffer(pt_control_stage, control_, bgfx::Access::ReadWrite);
}

/// Binds what every variant of the trace kernel (cs_pt_trace.eshader) reads and writes: the scene, the paths, their
/// hits and the queues.
void path_tracer::bind_trace_buffers() const
{
    scene_.bind(pt_scene_stage);
    bgfx::setBuffer(pt_paths_stage, paths_, bgfx::Access::ReadWrite);
    bgfx::setBuffer(pt_hits_stage, hits_, bgfx::Access::ReadWrite);
    bind_queues();
}

/**
 * @brief Sets the passes the next frames trace from the GPU's frame time, which holds the editor's own work beside
 *        them: a quarter more while the frame takes less than pt_frame_gpu_low_share of pt_frame_gpu_budget_ms (a
 *        pass costs less as pixels stop), an eighth fewer while it is past the budget, and no more than pt_frame_items
 *        allows. A device without a GPU timer traces one.
 */
void path_tracer::pace_passes()
{
    uint32_t pass_items = 0;
    for(uint32_t step = 0; step < get_wave_steps(); ++step)
    {
        pass_items += pt_step_dispatches + get_step_draws(step);
    }
    pass_items *= get_wave_count();
    const uint32_t most = std::max(1u, pt_frame_items / std::max(pass_items, 1u));
    frame_passes_ = std::min(frame_passes_, most);
    if(++frames_since_pacing_ < pt_pacing_frames)
    {
        return;
    }
    const auto* stats = bgfx::getStats();
    const double gpu_ms = stats != nullptr ? gfx::get_frame_gpu_ms(*stats) : 0.0;
    if(gpu_ms <= 0.0)
    {
        return;
    }
    if(gpu_ms < pt_frame_gpu_budget_ms * pt_frame_gpu_low_share && frame_passes_ < most)
    {
        frame_passes_ = std::min(most, frame_passes_ + std::max(frame_passes_ / 4, 1u));
        frames_since_pacing_ = 0;
    }
    else if(gpu_ms > pt_frame_gpu_budget_ms && frame_passes_ > 1)
    {
        frame_passes_ -= std::max(frame_passes_ / 8, 1u);
        frames_since_pacing_ = 0;
    }
}

/**
 * @brief The paths a wave of the current pass traces of each of its pixels: as many as its room holds for the pass's
 *        active pixels, up to pt_max_wave_samples, so a pass of few active pixels shares its fixed cost among more
 *        samples.
 */
auto path_tracer::get_wave_samples() const -> uint32_t
{
    return std::clamp(buffer_wave_paths_ / std::max(pass_pixels_, 1u), 1u, pt_max_wave_samples);
}

/// Wave @p index of the current pass: the active pixels its room holds at get_wave_samples paths each.
auto path_tracer::get_wave(uint32_t index) const -> wave
{
    const uint32_t samples = get_wave_samples();
    return {index * (buffer_wave_paths_ / samples), buffer_wave_paths_, samples};
}

/**
 * @brief The waves of the current pass: enough for its active pixels. A measure since the count can list more, whose
 *        last pixels then wait for the pass after the count arrives.
 */
auto path_tracer::get_wave_count() const -> uint32_t
{
    const uint32_t wave_pixels = buffer_wave_paths_ / get_wave_samples();
    return std::max(1u, (pass_pixels_ + wave_pixels - 1) / wave_pixels);
}

/// The buckets the hits sort into: the material slots, then the misses.
auto path_tracer::get_buckets() const -> uint32_t
{
    return materials_.get_draw_count(path_tracer_draw_set::all) + 1;
}

/// The shadow rounds each bounce takes: none when no material decides shadows.
auto path_tracer::get_shadow_rounds() const -> uint32_t
{
    return materials_.get_draw_count(path_tracer_draw_set::shadow_deciding) > 0 ? pt_shadow_rounds : 0;
}

/// The places of the hits' target: the records' stride.
auto path_tracer::get_record_stride() const -> uint32_t
{
    return pt_get_hit_target_rows(buffer_wave_paths_) * material_graph_path_hit::target_width;
}

/// The steps of a bounce: one for each of its shadow rounds, the last of which ends it; one where no material decides.
auto path_tracer::get_bounce_steps() const -> uint32_t
{
    return std::max(get_shadow_rounds(), 1u);
}

/// The steps of a wave: the camera's rays, then each bounce's.
auto path_tracer::get_wave_steps() const -> uint32_t
{
    return 1 + pt_max_bounces * get_bounce_steps();
}

/**
 * @brief Step @p step of a wave. Its draws shade every slot for the paths' hits (the camera rays' step, and the step
 *        that ends a bounce and traces the next one), the slots that decide shadows for a shadow round, nothing for the
 *        wave's last step. The step that ends a bounce also runs its last shadow round, so the profiler counts that
 *        round in its Bounce or Resolve row.
 */
auto path_tracer::get_step(uint32_t step) const -> wave_step
{
    wave_step result;
    if(step == 0)
    {
        result.is_camera = true;
        result.draws = path_tracer_draw_set::all;
        result.name = "Path Tracer/Camera Rays";
        return result;
    }
    const uint32_t steps = get_bounce_steps();
    result.bounce = (step - 1) / steps;
    result.round = (step - 1) % steps;
    result.ends_bounce = result.round + 1 == steps;
    if(!result.ends_bounce)
    {
        result.draws = path_tracer_draw_set::shadow_deciding;
        result.name = "Path Tracer/Shadow Round";
    }
    else if(result.bounce + 1 < pt_max_bounces)
    {
        result.draws = path_tracer_draw_set::all;
        result.name = "Path Tracer/Bounce";
    }
    else
    {
        result.name = "Path Tracer/Resolve";
    }
    return result;
}

auto path_tracer::get_step_draws(uint32_t step) const -> uint32_t
{
    const auto set = get_step(step).draws;
    return set ? materials_.get_draw_count(*set) : 0u;
}

/**
 * @brief Traces as much of the image as the frame allows (pace_passes, pt_frame_items): steps from the cursor on,
 *        whole passes while it can, stopping between steps, or between a step's draws, at the frame's budget.
 */
void path_tracer::trace_frame(const rendering::lit_image& lit)
{
    uint32_t items_left = pt_frame_items;
    uint32_t passes_done = 0;
    bool has_traced = false;
    while(passes_done < frame_passes_ && !is_converged())
    {
        const uint32_t step_draws = get_step_draws(cursor_.step);
        const uint32_t dispatches = cursor_.draw == 0 ? pt_step_dispatches : 0u;
        const bool has_room = items_left > dispatches && gfx::render_pass::get_passes_left() > pt_min_passes_left;
        if(has_traced && !has_room)
        {
            break;
        }
        if(cursor_ == cursor{})
        {
            begin_pass(lit);
        }
        // At least one draw, so even a frame of a single step gets on.
        const uint32_t draws = std::min(step_draws - cursor_.draw, std::max(items_left - std::min(items_left, dispatches), 1u));
        trace_wave_step(cursor_, draws, lit.sky);
        items_left -= std::min(items_left, dispatches + draws);
        has_traced = true;
        cursor_.draw += draws;
        if(cursor_.draw < step_draws)
        {
            continue;
        }
        cursor_.draw = 0;
        if(++cursor_.step < get_wave_steps())
        {
            continue;
        }
        cursor_.step = 0;
        if(++cursor_.wave < get_wave_count())
        {
            continue;
        }
        cursor_.wave = 0;
        ++passes_done;
        samples_ += get_wave_samples();
    }
}

/**
 * @brief Starts a pass: its waves take the active pixels as the last count found them, and the pixels are measured
 *        again first when that is due (needs_measure), with their count sent back.
 */
void path_tracer::begin_pass(const rendering::lit_image& lit)
{
    pass_pixels_ = active_pixels_;
    if(!needs_measure())
    {
        return;
    }
    gfx::render_pass pass("Path Tracer/Active Pixels");
    pass.touch();
    list_active_pixels(pass.id, lit);
    read_back_active_pixels(pass.id);
}

/**
 * @brief Whether the next pass measures the active pixels first: after the settings changed, or once it is due
 *        (next_measure_samples_) and no count is on its way, so each count that arrives is the latest measure's.
 */
auto path_tracer::needs_measure() const -> bool
{
    return must_measure_ || (samples_ >= next_measure_samples_ && counts_->pending == 0);
}

/// Lists the pixels the next passes trace (cs_pt_adapt.eshader) from their sums and @p lit's image.
void path_tracer::list_active_pixels(uint16_t view_id, const rendering::lit_image& lit)
{
    clear_.dispatch(view_id, active_, 0, 1);
    set_pass_uniforms({0, buffer_wave_paths_}, {});
    const math::vec4 params(settings_.noise_threshold / 255.0f, float(settings_.min_samples), 0.0f, 0.0f);
    gfx::set_uniform(kernel_.u_pt_adapt, params);
    gfx::set_uniform(kernel_.u_pre_exposure, lit.pre_exposure.to_uniform().data());
    lit.pre_exposure.bind();
    gfx::set_texture(kernel_.s_pt_lit, pt_adapt_lit_stage, lit.color->get_texture());
    bgfx::setBuffer(pt_sums_stage, sums_, bgfx::Access::Read);
    bgfx::setBuffer(pt_active_stage, active_, bgfx::Access::ReadWrite);
    gfx::dispatch(view_id, kernel_.adapt->native_handle(), compute_group_count(buffer_pixels_, pt_group_size));
    must_measure_ = false;
    next_measure_samples_ = std::max(samples_ + std::max(pt_measure_min_interval, samples_ / pt_measure_interval_share),
                                     settings_.min_samples);
}

/**
 * @brief Sends the count of the pixels @p view_id listed back to the CPU, which takes it a few frames later
 *        (take_active_pixels). A readback drains the GPU: one runs per measure at most.
 */
void path_tracer::read_back_active_pixels(uint16_t view_id)
{
    bgfx::setBuffer(pt_active_stage, active_, bgfx::Access::Read);
    bgfx::setImage(pt_adapt_count_stage,
                   active_count_image_->native_handle(),
                   0,
                   bgfx::Access::Write,
                   bgfx::TextureFormat::R32U);
    gfx::dispatch(view_id, kernel_.adapt_count->native_handle(), 1);
    // A view after the count's: a view runs its blits before its dispatches.
    gfx::render_pass copy("Path Tracer/Active Pixels Readback");
    const std::weak_ptr<active_counts> counts = counts_;
    const active_count measured{0, samples_, epoch_};
    const bool is_reading = readTexture(
        copy.id,
        active_count_image_->native_handle(),
        1,
        1,
        [counts, measured](ReadbackImage&& image)
        {
            const auto shared = counts.lock();
            if(!shared)
            {
                return;
            }
            --shared->pending;
            auto landed = measured;
            std::memcpy(&landed.pixels, image.pixels.data(), std::min(image.pixels.size(), sizeof(landed.pixels)));
            shared->landed = landed;
        },
        bgfx::TextureFormat::R32U);
    if(is_reading)
    {
        ++counts_->pending;
    }
}

/**
 * @brief Takes the active pixels' count that arrived last, unless the image started over or the settings changed
 *        since its measure. No active pixel left means the passes after that measure traced nothing: the image holds
 *        the samples it had then and is converged.
 */
void path_tracer::take_active_pixels()
{
    if(!counts_->landed)
    {
        return;
    }
    const active_count count = *counts_->landed;
    counts_->landed.reset();
    if(count.epoch != epoch_)
    {
        return;
    }
    active_pixels_ = count.pixels;
    if(active_pixels_ == 0)
    {
        samples_ = count.samples;
        cursor_ = {};
    }
}

/**
 * @brief Runs @p at's step of its wave in a view of its own: its kernels, unless an earlier frame ran them, then
 *        @p draws of its draws from at.draw on. A step draws into one of the two hits' targets, and its kernels read
 *        the other, which the step before drew into.
 */
void path_tracer::trace_wave_step(const cursor& at, uint32_t draws, const rendering::sky_radiance& sky) const
{
    const wave_step step = get_step(at.step);
    gfx::render_pass pass(step.name);
    pass.bind(hit_targets_[at.step % 2].get());
    const math::mat4 identity(1.0f);
    pass.set_view_proj(math::value_ptr(view_matrix_), math::value_ptr(identity));
    const wave paths = get_wave(at.wave);
    if(at.draw == 0)
    {
        run_step_kernels(pass.id, paths, step, *hit_targets_[(at.step + 1) % 2], sky);
    }
    if(step.draws && draws > 0)
    {
        materials_.submit(pass.id, records_, get_record_stride(), traced_.camera_position, *step.draws, at.draw, draws);
    }
}

/**
 * @brief The kernels of @p step: what consumes the surfaces the step before drew into @p surfaces (the camera rays at
 *        the first step; the shade of a bounce's hits, which casts their shadow rays, and the first shadow round; a
 *        later round, which resolves the round before's and traces on the rays they let through), then what the step's
 *        draws need: the round's pending shadow rays, or, after the bounce's last round, which queues none, the next
 *        bounce's hits, sorted by material and recorded. The wave's last step adds its paths to their pixels' sums.
 */
void path_tracer::run_step_kernels(uint16_t view_id,
                                   const wave& paths,
                                   const wave_step& step,
                                   const gfx::frame_buffer& surfaces,
                                   const rendering::sky_radiance& sky) const
{
    if(step.is_camera)
    {
        start_paths(view_id, paths);
        trace_paths(view_id, paths, 0);
        return;
    }
    const uint32_t pending = step.ends_bounce ? pt_no_queue : pt_get_pending_queue(step.round);
    if(step.round == 0)
    {
        shade_hits(view_id, paths, step.bounce, surfaces, sky);
        set_queue_args(view_id, paths, pt_get_next_paths_queue(step.bounce));
        trace_shadows(view_id, paths, step.bounce, pending);
    }
    else
    {
        resolve_shadows(view_id, paths, step.bounce, step.round, pending, surfaces);
    }
    if(!step.ends_bounce)
    {
        const pass_layout layout{step.bounce, step.round + 1, pending, pt_get_pending_queue(step.round + 1)};
        sort_hits(view_id, paths, layout);
        write_hit_records(view_id, paths, layout);
        return;
    }
    if(step.bounce + 1 < pt_max_bounces)
    {
        trace_paths(view_id, paths, step.bounce + 1);
    }
    else
    {
        resolve_paths(view_id, paths);
    }
}

/// Starts the wave's paths at its active pixels (pt_wave_pixels), from the camera, all in the first bounce's queue.
void path_tracer::start_paths(uint16_t view_id, const wave& paths) const
{
    set_pass_uniforms(paths, {0, 0, pt_queue_paths_a, pt_no_queue});
    const math::vec4 camera_position(traced_.camera_position, 1.0f);
    gfx::set_uniform(kernel_.u_pt_camera_position, &camera_position);
    gfx::set_uniform(kernel_.u_pt_clip_to_view, &traced_.clip_to_view);
    bgfx::setBuffer(pt_paths_stage, paths_, bgfx::Access::Write);
    bgfx::setBuffer(pt_sums_stage, sums_, bgfx::Access::Read);
    bgfx::setBuffer(pt_active_stage, active_, bgfx::Access::Read);
    bind_queues();
    bgfx::setBuffer(pt_args_stage, args_, bgfx::Access::ReadWrite);
    gfx::dispatch(view_id, kernel_.raygen->native_handle(), compute_group_count(paths.paths, pt_group_size));
}

/// The nearest hit of each path of bounce @p bounce's queue, sorted by material slot and recorded for the draws.
void path_tracer::trace_paths(uint16_t view_id, const wave& paths, uint32_t bounce) const
{
    const pass_layout layout{bounce, 0, pt_get_paths_queue(bounce), pt_get_next_paths_queue(bounce)};
    set_pass_uniforms(paths, layout);
    bind_trace_buffers();
    gfx::dispatch_indirect(view_id, kernel_.trace->native_handle(), args_, pt_args_rays, 1);
    sort_hits(view_id, paths, layout);
    write_hit_records(view_id, paths, layout);
}

/// What stops each shadow ray bounce @p bounce casts, its first round: its light reaches its path where nothing does,
/// and it waits in @p pending_queue where a surface whose material decides does. With no pending queue (the bounce's
/// last round) such a surface stops it too, and it is in shadow.
void path_tracer::trace_shadows(uint16_t view_id, const wave& paths, uint32_t bounce, uint32_t pending_queue) const
{
    set_pass_uniforms(paths, {bounce, 1, pt_queue_shadows, pending_queue});
    bind_trace_buffers();
    gfx::dispatch_indirect(view_id, kernel_.trace_shadows->native_handle(), args_, pt_args_shadows, 1);
}

/// Where each bucket's hits of @p layout's input queue start in the sorted order, and the dispatch over them.
void path_tracer::sort_hits(uint16_t view_id, const wave& paths, const pass_layout& layout) const
{
    set_pass_uniforms(paths, layout);
    bgfx::setBuffer(material_graph_path_hit::records_stage, records_, bgfx::Access::ReadWrite);
    bgfx::setBuffer(pt_control_stage, control_, bgfx::Access::ReadWrite);
    bgfx::setBuffer(pt_args_stage, args_, bgfx::Access::ReadWrite);
    gfx::dispatch(view_id, kernel_.sort->native_handle(), 1);
}

/// Each hit of @p layout's input queue at its place in the sorted order, with its record for the materials.
void path_tracer::write_hit_records(uint16_t view_id, const wave& paths, const pass_layout& layout) const
{
    set_pass_uniforms(paths, layout);
    scene_.bind(pt_scene_stage);
    bgfx::setBuffer(pt_paths_stage, paths_, bgfx::Access::Read);
    bgfx::setBuffer(pt_hits_stage, hits_, bgfx::Access::Read);
    bgfx::setBuffer(material_graph_path_hit::records_stage, records_, bgfx::Access::Write);
    bind_queues();
    gfx::dispatch_indirect(view_id, kernel_.hit_records->native_handle(), args_, pt_args_sorted, 1);
}

/**
 * @brief What each path of bounce @p bounce gathers at its hit from @p surfaces and the lights, or from the sky, its
 *        shadow ray and its next ray.
 */
void path_tracer::shade_hits(uint16_t view_id,
                             const wave& paths,
                             uint32_t bounce,
                             const gfx::frame_buffer& surfaces,
                             const rendering::sky_radiance& sky) const
{
    set_pass_uniforms(paths, {bounce, 0, pt_get_paths_queue(bounce), pt_get_next_paths_queue(bounce)});
    const math::vec4 light_params(float(lights_.get_light_count()), 0.0f, 0.0f, 0.0f);
    gfx::set_uniform(kernel_.u_gpu_light_params, light_params);
    kernel_.sky.submit(sky, pt_sky_environment_stage, pt_sky_cloud_stage);
    scene_.bind(pt_scene_stage);
    bgfx::setBuffer(pt_lights_stage, lights_.get_buffer(), bgfx::Access::Read);
    bgfx::setBuffer(pt_paths_stage, paths_, bgfx::Access::ReadWrite);
    bgfx::setBuffer(pt_hits_stage, hits_, bgfx::Access::Read);
    bgfx::setBuffer(material_graph_path_hit::records_stage, records_, bgfx::Access::Read);
    bgfx::setBuffer(pt_sky_map_stage, sky_map_, bgfx::Access::Read);
    bind_queues();
    gfx::set_texture(kernel_.s_pt_hit_color, pt_hit_color_stage, surfaces.get_texture(0));
    gfx::set_texture(kernel_.s_pt_hit_normal, pt_hit_normal_stage, surfaces.get_texture(1));
    gfx::set_texture(kernel_.s_pt_hit_emissive, pt_hit_emissive_stage, surfaces.get_texture(2));
    gfx::dispatch_indirect(view_id, kernel_.shade->native_handle(), args_, pt_args_sorted, 1);
}

/**
 * @brief Shadow round @p round of bounce @p bounce, after the first: each shadow ray the round before left waiting on
 *        its surface's material (@p surfaces) is stopped there, or traced on as in the first round into
 *        @p pending_queue.
 */
void path_tracer::resolve_shadows(uint16_t view_id,
                                  const wave& paths,
                                  uint32_t bounce,
                                  uint32_t round,
                                  uint32_t pending_queue,
                                  const gfx::frame_buffer& surfaces) const
{
    // The step is the one that recorded the hits it resolves (PT_SHADOW_STEP), as the hits' records and dither took it.
    set_pass_uniforms(paths, {bounce, round, pt_get_pending_queue(round - 1), pending_queue});
    bind_trace_buffers();
    gfx::set_texture(kernel_.s_pt_hit_emissive, pt_hit_emissive_stage, surfaces.get_texture(2));
    gfx::dispatch_indirect(view_id, kernel_.shadow_resolve->native_handle(), args_, pt_args_sorted, 1);
}

/// The dispatches over the paths of @p paths_queue and over the shadow rays the bounce cast, as they stand now.
void path_tracer::set_queue_args(uint16_t view_id, const wave& paths, uint32_t paths_queue) const
{
    set_pass_uniforms(paths, {0, 0, paths_queue, pt_no_queue});
    bgfx::setBuffer(pt_control_stage, control_, bgfx::Access::ReadWrite);
    bgfx::setBuffer(pt_args_stage, args_, bgfx::Access::ReadWrite);
    gfx::dispatch(view_id, kernel_.queue_args->native_handle(), 1);
}

/// Builds the sky map of @p sky: its finest levels a group of texels at a time, then the levels above them.
void path_tracer::build_sky_map(uint16_t view_id, const rendering::sky_radiance& sky) const
{
    kernel_.sky.submit(sky, pt_sky_environment_stage, pt_sky_cloud_stage);
    bgfx::setBuffer(pt_sky_map_stage, sky_map_, bgfx::Access::ReadWrite);
    gfx::dispatch(view_id, kernel_.sky_map->native_handle(), pt_sky_map_groups);
    bgfx::setBuffer(pt_sky_map_stage, sky_map_, bgfx::Access::ReadWrite);
    gfx::dispatch(view_id, kernel_.sky_map_top->native_handle(), 1);
}

/// Adds what the paths of each pixel of the wave gathered to its sums, one thread a pixel.
void path_tracer::resolve_paths(uint16_t view_id, const wave& paths) const
{
    set_pass_uniforms(paths, {pt_max_bounces, 0, pt_no_queue, pt_no_queue});
    bgfx::setBuffer(pt_paths_stage, paths_, bgfx::Access::Read);
    bgfx::setBuffer(pt_sums_stage, sums_, bgfx::Access::ReadWrite);
    bgfx::setBuffer(pt_active_stage, active_, bgfx::Access::Read);
    gfx::dispatch(view_id, kernel_.resolve->native_handle(), compute_group_count(paths.paths / paths.samples, pt_group_size));
}

auto path_tracer::compose(const rendering::lit_image& lit) -> gfx::frame_buffer::ptr
{
    const auto& lit_texture = lit.color->get_texture();
    auto output =
        get_output_frame_buffer(lit.rview, "PATH_TRACER", lit_texture->get_size(), nullptr, lit_texture->info.format);

    gfx::render_pass pass("Path Tracer/Compose");
    pass.bind(output.get());
    set_pass_uniforms({0, traced_.width * traced_.height}, {});
    gfx::set_uniform(kernel_.u_pre_exposure, lit.pre_exposure.to_uniform().data());
    const std::array<float, 4> compose_params{traced_share_ * float(traced_.width),
                                              settings_.shows_samples ? 1.0f : 0.0f,
                                              float(samples_),
                                              0.0f};
    gfx::set_uniform(kernel_.u_pt_compose, compose_params.data());
    lit.pre_exposure.bind();
    gfx::set_texture(kernel_.s_pt_lit, pt_compose_lit_stage, lit_texture);
    bgfx::setBuffer(pt_compose_sums_stage, sums_, bgfx::Access::Read);
    bgfx::setState(gfx::clip_quad(1.0f) | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
    bgfx::submit(pass.id, kernel_.compose->native_handle());
    bgfx::setState(BGFX_STATE_DEFAULT);
    return output;
}

auto path_tracer::render(rtti::context& ctx, const rendering::lit_image& lit) -> gfx::frame_buffer::ptr
{
    if(lit.color == nullptr || !kernel_.compose)
    {
        return nullptr;
    }
    scene_.update(ctx, lit.scn, lit.render_mask, lit.cam.get_position());
    materials_.update(ctx, scene_.get_materials());
    if(is_preparing() || !begin_programs())
    {
        return nullptr;
    }

    const auto size = lit.color->get_size();
    const uint32_t pixel_count = size.width * size.height;
    if(pixel_count == 0)
    {
        return nullptr;
    }
    const math::vec3 eye = lit.cam.get_position();
    lights_.update(lit.scn, gpu_light_buffer::intensity_kind::direct, {&eye, 1});
    trace_key key;
    // Inverted in double, as the camera inverts its own: a near plane of a centimetre leaves little to float.
    const math::mat4 view_to_clip = lit.cam.get_projection_unjittered().get_matrix() * lit.cam.get_view_relative().get_matrix();
    key.clip_to_view = math::mat4(glm::inverse(glm::dmat4(view_to_clip)));
    key.camera_position = lit.cam.get_position();
    key.width = size.width;
    key.height = size.height;
    key.scene_revision = scene_.get_revision();
    key.materials_revision = materials_.get_revision();
    key.lights_revision = lights_.get_revision();
    key.sky = lit.sky;
    key.kernels = get_kernels_key();
    view_matrix_ = lit.cam.get_view().get_matrix();
    const bool has_new_buffers = prepare_buffers(pixel_count, get_buckets());
    const bool starts_over = has_new_buffers || key != traced_;
    traced_ = key;
    take_active_pixels();

    if(starts_over)
    {
        // The control words start at 0: after that every sort leaves each bucket's count at 0 for the next.
        gfx::render_pass clear("Path Tracer/Clear");
        clear.touch();
        clear_.dispatch(clear.id, sums_, 0, pixel_count * pt_sum_words);
        clear_.dispatch(clear.id, control_, 0, pt_queues + 2 * bucket_capacity_);
        const sky_map_key sky_key{lit.sky, key.kernels};
        if(!mapped_sky_ || *mapped_sky_ != sky_key)
        {
            build_sky_map(clear.id, lit.sky);
            mapped_sky_ = sky_key;
        }
        samples_ = 0;
        cursor_ = {};
        active_pixels_ = pixel_count;
        ++epoch_;
        // Every pixel has fewer samples than the minimum: the measure lists them all, a count the CPU knows.
        list_active_pixels(clear.id, lit);
    }
    pace_passes();
    trace_frame(lit);

    return compose(lit);
}

} // namespace unravel
