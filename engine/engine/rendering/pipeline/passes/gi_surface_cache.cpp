#include "gi_surface_cache.h"

#include "gi_object_grid.h"

#include "gi_pass_common.h"
#include "pass_helpers.h"

#include <engine/assets/asset_manager.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/default_textures.h>
#include <engine/rendering/gi/gi_constants.h>
#include <engine/rendering/gi/gi_pass_constants.h>
#include <engine/rendering/gi/surface_cache_system.h>
#include <engine/rendering/gi/surface_cache_view.h>
#include <engine/rendering/render_feature_support.h>

#include <graphics/device_caps.h>
#include <graphics/graphics.h>
#include <graphics/render_pass.h>
#include <logging/logging.h>

#include <algorithm>
#include <bit>

namespace unravel
{
namespace
{

/// Threads per group edge of the copy, lighting and radiosity kernels (NUM_THREADS(8, 8, 1)), also their tile.
constexpr uint32_t tile_size = 8;
/// float4s per copy page record (gi_surface_cache_lighting.sh GI_CARD_COPY_PAGE_STRIDE).
constexpr uint32_t copy_page_stride = 6;
/// float4s per lighting page record (cs_gi_card_lighting.eshader, gi_tile_records.sh GI_LIGHT_PAGE_STRIDE).
constexpr uint32_t light_page_stride = 4;
/// A tile list's words (gi_tile_records.sh): four per float4, page x 256 + column x 16 + row, in 8-texel tiles.
constexpr uint32_t tile_words_per_vec4 = 4;
constexpr uint32_t tile_word_page_scale = 256;
constexpr uint32_t tile_word_column_scale = 16;
/// A float holds every integer up to 2^24, so a word stays exact for every page the lighting schedules.
static_assert(uint64_t(gi_scene::max_lit_pages_per_update) * tile_word_page_scale <= (uint64_t(1) << 24u));
/// The brightest a radiosity ray's radiance may be (its largest channel), in pre-exposed units: brighter rays are
/// scaled down to it.
constexpr float radiosity_max_ray_intensity = 40.0f;
/// Threads of a radiosity trace or filter group (gi_radiosity_common.sh GI_RADIOSITY_GROUP_THREADS).
constexpr uint32_t radiosity_group_threads = 64;
/// bgfx's per-dimension dispatch limit: larger tile lists go out in several dispatches.
constexpr uint32_t max_groups_per_dispatch = 65535;
/// The sun shadow mask's words per tile: a byte per texel (gi_card_sun_shadow.sh GI_SUN_SHADOW_TILE_WORDS).
constexpr uint32_t sun_shadow_tile_words = 16;
/// The fewest tiles the mask's buffer holds; it grows by doubling.
constexpr uint32_t sun_shadow_min_buffer_tiles = 1024;
/// The variants of fs_gi_scene_debug.eshader, in the order of gi_surface_cache::debug_view.
constexpr std::array<const char*, 4> gi_scene_debug_variants = {"default", "atlas", "coverage", "object_grid"};
/// Mixes a material's address into its card capture key (gi_scene::source::material_key) before its revisions.
constexpr uint64_t material_key_multiplier = 0x9E3779B97F4A7C15ull;
/// Mix the material's two revisions into the key apart, so a step of each cannot cancel out.
constexpr uint64_t state_revision_multiplier = 0xC2B2AE3D27D4EB4Full;
constexpr uint64_t instance_values_revision_multiplier = 0x165667B19E3779F9ull;
/// The fewest updates between two captures a source's per-instance material values cause (about half a second).
constexpr uint32_t instance_values_recapture_updates = 30;
/// How often the gates of sources no longer drawn are dropped, and how long they are kept.
constexpr uint32_t instance_values_gate_sweep_updates = 64;
/// Copy tiles per dispatch row (gi_surface_cache_lighting.sh GI_CARD_COPY_DISPATCH_WIDTH).
constexpr uint32_t copy_dispatch_width = 256;

/// Groups (x, y) of a copy / resample dispatch over @p tiles tiles, in rows of copy_dispatch_width.
auto get_copy_dispatch(uint32_t tiles) -> math::uvec2
{
    return {std::min(tiles, copy_dispatch_width), (tiles + copy_dispatch_width - 1u) / copy_dispatch_width};
}
/// Instances changed in one update beyond which the direct lighting relights every page instead of placing them, and
/// the occluder-light tests per page beyond which it does the same.
constexpr size_t max_direct_occluder_changes = 256;
constexpr size_t max_direct_occluder_tests = 4096;
/// The capture camera for the G-buffer shader's distance dither sits this far in front of the card.
constexpr float capture_far_eye_distance = 1.0e5f;
/// The debug views' mesh distance-field march (the coverage view): its step count and surface bias.
constexpr float debug_max_steps = 256.0f;
constexpr float debug_surface_bias = 0.5f;
/// Updates between surface cache stats lines in the log.
constexpr uint32_t stats_log_period = 300;
/// A viewer's record serves the frame it was made in and the next: a camera that rendered last frame still counts.
constexpr uint64_t viewer_lifetime_frames = 1;
/// A fixed 50 m global distance field level 0, at the layout's 252 voxels per axis: experiment_fixed_card_tolerance
/// measures the card sampling bias of global-SDF hits in its voxel extents.
constexpr float fixed_card_tolerance_extent = 50.0f;

using gi_pass::upload_vec4_table;

/// The GI scene settings the project's Global Illumination settings ask for, within the scene's limits.
auto make_scene_settings(const gi_project_settings& project) -> gi_scene::settings
{
    gi_scene::settings s;
    s.atlas_size = uint32_t(project.surface_cache_atlas_size);
    s.capture_atlas_size = uint32_t(project.card_capture_atlas_size);
    s.max_captures_per_frame = std::max(project.card_captures_per_frame, 1u);
    s.texel_density_scale = std::max(project.card_texel_density_scale, 0.0f);
    s.max_texel_density = std::max(project.card_max_texel_density, 0.0f);
    s.card_max_resolution = std::max(project.card_max_resolution, 1u);
    const bool is_high = project.global_illumination_quality == gi_project_settings::quality_level::high;
    s.card_min_resolution =
        std::max(project.card_min_resolution, is_high ? gi_pass::high_card_min_resolution : 1u);
    s.mesh_cards_min_size = std::max(project.mesh_cards_min_size, 0.0f);
    s.card_capture_refresh_fraction = std::clamp(project.card_capture_refresh_fraction, 0.0f, 1.0f);
    s.lighting_update_factor_scale = is_high ? gi_pass::high_lighting_update_factor_scale : 1u;
    return s;
}

/// The surface cache atlases' formats (gi_surface_cache_lighting.sh): lighting and emissive in R11G11B10 float,
/// card depth in R16 unorm, the card-space normal in two unorm channels. The final lighting keeps RGBA16F: its alpha
/// carries the card depth for the hit tracers.
constexpr auto lighting_atlas_format = bgfx::TextureFormat::RG11B10F;
constexpr auto depth_atlas_format = bgfx::TextureFormat::R16;
constexpr auto normal_atlas_format = bgfx::TextureFormat::RG8;
constexpr auto final_atlas_format = bgfx::TextureFormat::RGBA16F;
/// The direct and indirect atlases' format under WebGPU, which reads and writes rg11b10f through no binding: the card
/// copy and the radiosity integrate do (render_feature_support asks for it).
constexpr auto webgpu_bounce_atlas_format = bgfx::TextureFormat::RGBA16F;

/// The direct and indirect atlases' format: the shaders declare the same (gi_image_formats.sh GI_BOUNCE_ATLAS_FORMAT).
auto get_bounce_atlas_format() -> bgfx::TextureFormat::Enum
{
    return gfx::get_device_caps().renderer == bgfx::RendererType::WebGPU ? webgpu_bounce_atlas_format
                                                                         : lighting_atlas_format;
}

/// The frame index the atlas stores dither by (GiQuantizeCardLighting).
auto get_store_frame_index() -> float
{
    return gi_pass::get_frame_index(gfx::get_render_frame());
}

/// @p layout with fewer rays per probe when its trace atlas, a hemisphere per probe of a surface cache atlas of
/// @p atlas_size, would pass the device's largest texture.
auto fit_radiosity_layout(gi_pass::radiosity_layout layout, uint32_t atlas_size) -> gi_pass::radiosity_layout
{
    const uint32_t probe_atlas_size = std::max(atlas_size / layout.probe_spacing, 1u);
    const uint32_t max_hemisphere = std::max(gfx::get_device_caps().max_texture_size / probe_atlas_size, 1u);
    layout.hemisphere_resolution = std::min(layout.hemisphere_resolution, max_hemisphere);
    return layout;
}

auto make_atlas(uint32_t size, bgfx::TextureFormat::Enum format) -> gfx::texture::ptr
{
    return std::make_shared<gfx::texture>(uint16_t(size),
                                          uint16_t(size),
                                          false,
                                          1,
                                          format,
                                          BGFX_TEXTURE_COMPUTE_WRITE | BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP);
}

auto make_capture_texture(uint32_t size, bgfx::TextureFormat::Enum format, uint64_t extra_flags = 0) -> gfx::texture::ptr
{
    return std::make_shared<gfx::texture>(uint16_t(size),
                                          uint16_t(size),
                                          false,
                                          1,
                                          format,
                                          BGFX_TEXTURE_RT | BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP | extra_flags);
}

/// Appends the words of page record @p page's 8 x 8 tiles, of a page of @p size texels, to @p words.
void append_tile_words(std::vector<float>& words, uint32_t page, const math::uvec2& size)
{
    for(uint32_t y = 0; y < size.y; y += tile_size)
    {
        for(uint32_t x = 0; x < size.x; x += tile_size)
        {
            const uint32_t word = page * tile_word_page_scale + (x / tile_size) * tile_word_column_scale + y / tile_size;
            words.push_back(float(word));
        }
    }
}

/// Appends @p words to @p table, four per float4, after its page records; returns the float4 the words start at.
auto append_tile_words_table(std::vector<math::vec4>& table, const std::vector<float>& words) -> uint32_t
{
    const auto base = uint32_t(table.size());
    for(size_t i = 0; i < words.size(); i += tile_words_per_vec4)
    {
        math::vec4 packed(0.0f);
        for(size_t lane = 0; lane < tile_words_per_vec4 && i + lane < words.size(); ++lane)
        {
            packed[int(lane)] = words[i + lane];
        }
        table.push_back(packed);
    }
    return base;
}

/// Appends a lighting page record (gi_tile_records.sh GiLightTile): (atlas offset, card, update index), the card
/// UV rectangle, (atlas offset, size), the page's mip span (page table offset, size in pages).
void append_light_page(std::vector<math::vec4>& records,
                       uint32_t update_index,
                       const gi_scene::resident_page& page)
{
    records.emplace_back(float(page.atlas_offset.x), float(page.atlas_offset.y), float(page.card_index), float(update_index));
    records.push_back(page.card_uv_rect);
    records.emplace_back(float(page.atlas_offset.x), float(page.atlas_offset.y), float(page.size.x), float(page.size.y));
    records.emplace_back(float(page.mip_page_table_offset),
                         float(page.mip_size_in_pages.x),
                         float(page.mip_size_in_pages.y),
                         0.0f);
}

void bind_atlas_image(uint8_t stage, const gfx::texture::ptr& tex, bgfx::Access::Enum access, bgfx::TextureFormat::Enum format)
{
    bgfx::setImage(stage, tex->native_handle(), 0, access, format);
}

/// The record of @p light in @p lights as cs_gi_card_lighting.eshader's u_gi_card_sun takes it: -1 without one.
auto get_light_record(const gpu_light_buffer& lights, entt::entity light) -> float
{
    const auto& entities = lights.get_light_entities();
    const auto found = std::find(entities.begin(), entities.end(), light);
    return found != entities.end() ? float(found - entities.begin()) : -1.0f;
}

} // namespace

void gi_surface_cache::uniforms::cache_uniforms()
{
    cache_uniform(nullptr, u_gi_card_copy, "u_gi_card_copy", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_gi_card_lighting, "u_gi_card_lighting", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, s_cloudShadow, "s_cloudShadow", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, u_cloudShadow, "u_cloudShadow", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_cloudShadow2, "u_cloudShadow2", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_gi_radiosity, "u_gi_radiosity", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_gi_surface_cache, "u_gi_surface_cache", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_gi_hit_lighting, "u_gi_hit_lighting", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_gi_debug, "u_gi_debug", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_gi_debug2, "u_gi_debug2", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_sdf_params, "u_sdf_params", bgfx::UniformType::Vec4);
    cache_uniform(nullptr,
                  u_sdf_grid_params,
                  "u_sdf_grid_params",
                  bgfx::UniformType::Vec4,
                  uint16_t(gi::GI_SDF_GRID_PARAMS_VEC4));
    cache_uniform(nullptr,
                  u_sdf_clipmap_levels,
                  "u_sdf_clipmap_levels",
                  bgfx::UniformType::Vec4,
                  uint16_t(global_sdf_clipmap::level_count));
    cache_uniform(nullptr, u_sdf_clipmap_params, "u_sdf_clipmap_params", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_gpu_light_params, "u_gpu_light_params", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, s_gi_capture_rt0, "s_gi_capture_rt0", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_capture_rt1, "s_gi_capture_rt1", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_capture_rt2, "s_gi_capture_rt2", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_capture_depth, "s_gi_capture_depth", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_card_albedo, "s_gi_card_albedo", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_card_normal, "s_gi_card_normal", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_card_emissive, "s_gi_card_emissive", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_card_depth, "s_gi_card_depth", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_card_direct, "s_gi_card_direct", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_card_indirect, "s_gi_card_indirect", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_radiosity_frames, "s_gi_radiosity_frames", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_resample_direct, "s_gi_resample_direct", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_resample_indirect, "s_gi_resample_indirect", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_capture_rt3, "s_gi_capture_rt3", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_card_final, "s_gi_card_final", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_env_sh, "s_gi_env_sh", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, u_gi_debug3, "u_gi_debug3", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, s_gi_debug_values, "s_gi_debug_values", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_radiosity_trace, "s_gi_radiosity_trace", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_radiosity_sh_r, "s_gi_radiosity_sh_r", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_radiosity_sh_g, "s_gi_radiosity_sh_g", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_gi_radiosity_sh_b, "s_gi_radiosity_sh_b", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_sdf_atlas, "s_sdf_atlas", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_sdf_clipmap, "s_sdf_clipmap", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_sdf_clipmap_coverage, "s_sdf_clipmap_coverage", bgfx::UniformType::Sampler);
    canopy.cache_uniforms();
    cache_uniform(nullptr, s_sdf_clipmap_mip, "s_sdf_clipmap_mip", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, u_terrain_sun_shadow, "u_terrain_sun_shadow", bgfx::UniformType::Vec4, 3);
    cache_uniform(nullptr, s_terrain_sun_shadow, "s_terrain_sun_shadow", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, u_gi_card_sun, "u_gi_card_sun", bgfx::UniformType::Vec4);
}

gi_surface_cache::~gi_surface_cache()
{
    gi_pass::destroy_handle(scene_buffer_);
    gi_pass::destroy_handle(copy_tile_buffer_);
    gi_pass::destroy_handle(resample_table_buffer_);
    gi_pass::destroy_handle(page_ages_buffer_);
    gi_pass::destroy_handle(light_tile_buffer_);
    gi_pass::destroy_handle(sun_shadow_buffer_);
}

auto gi_surface_cache::init(rtti::context& ctx) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    uniforms_.cache_uniforms();
    const auto load = [&](const char* name, const char* variant = gfx::shader::DEFAULT_VARIANT) -> gpu_program::ptr
    {
        auto shader = am.get_asset<gfx::shader>(std::string("engine:/data/shaders/gi/") + name + ".eshader");
        return std::make_shared<gpu_program>(shader, variant);
    };
    copy_program_ = load("cs_gi_card_copy");
    resample_program_ = load("cs_gi_card_resample");
    lighting_program_ = load("cs_gi_card_lighting");
    lighting_detail_sun_program_ = load("cs_gi_card_lighting", "detail_sun");
    sun_shadow_program_ = load("cs_gi_card_sun_shadow");
    radiosity_trace_program_ = load("cs_gi_radiosity_trace");
    radiosity_sh_program_ = load("cs_gi_radiosity_sh");
    radiosity_integrate_program_ = load("cs_gi_radiosity_integrate");
    auto vs_clip_quad = am.get_asset<gfx::shader>("engine:/data/shaders/vs_clip_quad.eshader");
    auto fs_debug = am.get_asset<gfx::shader>("engine:/data/shaders/gi/fs_gi_scene_debug.eshader");
    static_assert(gi_scene_debug_variants.size() == size_t(debug_view::count), "a variant per debug view");
    for(size_t view = 0; view < debug_programs_.size(); ++view)
    {
        debug_programs_[view] =
            std::make_unique<gpu_program>(vs_clip_quad, gfx::shader::DEFAULT_VARIANT, fs_debug, gi_scene_debug_variants[view]);
    }
    feedback_.init(ctx);
    // The atlases come with the first update with a user (has_targets).
    scene_.init(gi_scene::settings{});
    if(!is_ready() && gi_pass::is_supported())
    {
        APPLOG_WARNING("[GI] Surface cache programs failed to load; the surface cache is unavailable.");
    }
    return is_ready();
}

auto gi_surface_cache::acquire(rtti::context& ctx) -> std::shared_ptr<gi_surface_cache>
{
    // surface_cache_system walks one world per frame for every camera; its cards are this one cache's.
    static std::weak_ptr<gi_surface_cache> shared;
    if(auto existing = shared.lock())
    {
        return existing;
    }
    auto created = std::make_shared<gi_surface_cache>();
    created->init(ctx);
    shared = created;
    return created;
}

void gi_surface_cache::add_user()
{
    ++user_count_;
}

void gi_surface_cache::remove_user()
{
    if(user_count_ == 0u)
    {
        return;
    }
    --user_count_;
    if(user_count_ == 0u)
    {
        release_targets();
    }
}

void gi_surface_cache::register_viewer(const void* key,
                                       const gi_scene::viewer& viewer,
                                       const global_sdf_clipmap* clipmap,
                                       uint64_t frame)
{
    viewer_record& record = viewers_[key];
    record.viewer = viewer;
    record.frame = frame;
    record.has_field = clipmap != nullptr;
    if(clipmap == nullptr)
    {
        return;
    }
    for(uint32_t level = 0; level < global_sdf_clipmap::level_count; ++level)
    {
        const auto& lvl = clipmap->get_level(level);
        field_level_record& copy = record.field_levels[level];
        copy.compose_serial = lvl.compose_serial;
        copy.is_unscrolled_partial = lvl.is_partial && lvl.scroll_shift == math::ivec3(0);
        copy.boxes.clear();
        for(const auto& box : lvl.partial_boxes)
        {
            const math::vec3 box_min = lvl.origin + math::vec3(box.min) * lvl.voxel_size;
            copy.boxes.emplace_back(box_min, box_min + math::vec3(box.size) * lvl.voxel_size);
        }
    }
}

void gi_surface_cache::forget_viewer(const void* key)
{
    viewers_.erase(key);
}

auto gi_surface_cache::claim_update(uint64_t frame) -> bool
{
    if(claimed_frame_ == frame)
    {
        return false;
    }
    claimed_frame_ = frame;
    return true;
}

auto gi_surface_cache::schedule_viewers(uint64_t frame) -> std::vector<gi_scene::viewer>
{
    // The last schedule's pages of a viewer that did not light them (its camera stopped rendering) are due again.
    for(uint32_t index = 0; index < uint32_t(lit_viewers_.size()); ++index)
    {
        if(lit_viewers_[index] == 0u)
        {
            scene_.revoke_lighting(index);
        }
    }
    std::vector<gi_scene::viewer> viewers;
    scheduled_viewers_.clear();
    for(auto it = viewers_.begin(); it != viewers_.end();)
    {
        if(it->second.frame + viewer_lifetime_frames < frame)
        {
            it = viewers_.erase(it);
            continue;
        }
        viewers.push_back(it->second.viewer);
        scheduled_viewers_.push_back(it->first);
        ++it;
    }
    lit_viewers_.assign(viewers.size(), 0u);
    return viewers;
}

auto gi_surface_cache::is_ready() const -> bool
{
    const auto valid = [](const gpu_program* program)
    {
        return program != nullptr && program->is_valid();
    };
    const bool are_debug_views_valid = std::all_of(debug_programs_.begin(),
                                                   debug_programs_.end(),
                                                   [&](const std::unique_ptr<gpu_program>& program)
                                                   {
                                                       return valid(program.get());
                                                   });
    return valid(copy_program_.get()) && valid(resample_program_.get()) && valid(lighting_program_.get()) &&
           valid(radiosity_trace_program_.get()) && valid(radiosity_sh_program_.get()) &&
           valid(radiosity_integrate_program_.get()) && are_debug_views_valid;
}

auto gi_surface_cache::begin_programs() -> bool
{
    const bool are_debug_views_begun = std::all_of(debug_programs_.begin(),
                                                   debug_programs_.end(),
                                                   [](const std::unique_ptr<gpu_program>& program)
                                                   {
                                                       return begin_program(program);
                                                   });
    return begin_program(copy_program_) && begin_program(resample_program_) && begin_program(lighting_program_) &&
           begin_program(radiosity_trace_program_) && begin_program(radiosity_sh_program_) &&
           begin_program(radiosity_integrate_program_) && are_debug_views_begun;
}

auto gi_surface_cache::get_debug_view(debug_mode mode) -> debug_view
{
    switch(mode)
    {
        case debug_mode::card_atlas:
            return debug_view::atlas;
        case debug_mode::card_coverage:
            return debug_view::coverage;
        case debug_mode::object_grid:
            return debug_view::object_grid;
        default:
            return debug_view::scene;
    }
}

void gi_surface_cache::create_targets()
{
    const auto& s = scene_.get_settings();
    albedo_atlas_ = make_atlas(s.atlas_size, bgfx::TextureFormat::RGBA8);
    normal_atlas_ = make_atlas(s.atlas_size, normal_atlas_format);
    emissive_atlas_ = make_atlas(s.atlas_size, lighting_atlas_format);
    depth_atlas_ = make_atlas(s.atlas_size, depth_atlas_format);
    direct_atlas_ = make_atlas(s.atlas_size, get_bounce_atlas_format());
    indirect_atlas_ = make_atlas(s.atlas_size, get_bounce_atlas_format());
    final_atlas_ = make_atlas(s.atlas_size, final_atlas_format);
    // New radiosity atlases at the current layout.
    radiosity_trace_atlas_.reset();
    ensure_radiosity_targets(radiosity_layout_);
    radiosity_frames_ = make_atlas(s.atlas_size / tile_size, bgfx::TextureFormat::R32F);
    resample_direct_ = make_atlas(s.capture_atlas_size, bgfx::TextureFormat::RGBA16F);
    resample_indirect_ = make_atlas(s.capture_atlas_size, bgfx::TextureFormat::RGBA16F);
    // The G-buffer program's four targets, in its formats (the base colour's sRGB, EncodeGBuffer), plus depth.
    std::vector<gfx::texture::ptr> targets = {make_capture_texture(s.capture_atlas_size, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_SRGB),
                                              make_capture_texture(s.capture_atlas_size, bgfx::TextureFormat::RGBA16F),
                                              make_capture_texture(s.capture_atlas_size, bgfx::TextureFormat::RGBA16F),
                                              make_capture_texture(s.capture_atlas_size, bgfx::TextureFormat::RGBA8),
                                              make_capture_texture(s.capture_atlas_size, bgfx::TextureFormat::D32F)};
    capture_target_ = std::make_shared<gfx::frame_buffer>(targets);
}

void gi_surface_cache::release_targets()
{
    if(!has_targets())
    {
        return;
    }
    for(auto* texture : {&albedo_atlas_, &normal_atlas_, &emissive_atlas_, &depth_atlas_, &direct_atlas_, &indirect_atlas_,
                         &final_atlas_, &radiosity_trace_atlas_, &radiosity_sh_r_, &radiosity_sh_g_, &radiosity_sh_b_,
                         &radiosity_frames_, &resample_direct_, &resample_indirect_})
    {
        texture->reset();
    }
    capture_target_.reset();
    // The maps the last camera lit with go with it.
    cloud_shadow_ = {};
    terrain_shadow_ = {};
    detail_sun_ = entt::null;
    previous_mask_sun_ = entt::null;
    gi_pass::destroy_handle(sun_shadow_buffer_);
    sun_shadow_buffer_tiles_ = 0;
    scene_.init(scene_.get_settings());
    is_lit_ = false;
    has_previous_lighting_inputs_ = false;
    previous_compose_serials_.clear();
    scheduled_viewers_.clear();
    lit_viewers_.clear();
    direct_ranges_.clear();
    radiosity_ranges_.clear();
}

void gi_surface_cache::ensure_radiosity_targets(const gi_pass::radiosity_layout& layout)
{
    if(radiosity_trace_atlas_ && layout == radiosity_layout_)
    {
        return;
    }
    // A new layout starts its probes over; the indirect atlas keeps the lighting it accumulated.
    radiosity_layout_ = layout;
    const uint32_t probe_atlas_size = scene_.get_settings().atlas_size / layout.probe_spacing;
    radiosity_trace_atlas_ = make_atlas(probe_atlas_size * layout.hemisphere_resolution, lighting_atlas_format);
    radiosity_sh_r_ = make_atlas(probe_atlas_size, bgfx::TextureFormat::RGBA16F);
    radiosity_sh_g_ = make_atlas(probe_atlas_size, bgfx::TextureFormat::RGBA16F);
    radiosity_sh_b_ = make_atlas(probe_atlas_size, bgfx::TextureFormat::RGBA16F);
}

auto gi_surface_cache::get_feedback() -> gi_surface_cache_feedback*
{
    const bool can_feed_back = get_render_feature_support().is_available(render_feature::gi_page_feedback);
    return uses_hi_res_pages_ && can_feed_back && feedback_.begin_programs() && has_targets() ? &feedback_ : nullptr;
}

auto gi_surface_cache::has_lighting() const -> bool
{
    return is_lit_ && has_targets();
}

void gi_surface_cache::bind_for_sampling(uint8_t scene_stage,
                                         uint8_t final_stage,
                                         uint8_t grid_stage,
                                         bool enabled,
                                         const gi_object_grid& object_grid) const
{
    const bool use = enabled && has_lighting() && object_grid.has_grid();
    bgfx::setBuffer(scene_stage, scene_buffer_, bgfx::Access::Read);
    gfx::set_texture(uniforms_.s_gi_card_final,
                     final_stage,
                     final_atlas_ ? final_atlas_ : default_textures::get().black_texture());
    object_grid.bind(grid_stage, card_bias_scale_);
    gfx::set_uniform(uniforms_.u_gi_surface_cache, get_surface_cache_params());
    const math::vec4 hit_lighting(use ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    gfx::set_uniform(uniforms_.u_gi_hit_lighting, hit_lighting);
}

auto gi_surface_cache::get_surface_cache_params() const -> math::vec4
{
    return {float(scene_.get_settings().atlas_size),
            float(page_table_base_),
            float(instance_table_base_),
            float(scene_.get_instance_table().size() / gi_scene::instance_stride)};
}

auto gi_surface_cache::collect_direct_lighting_changes(const surface_cache_system& gi_scene)
    -> gi_scene::direct_lighting_changes
{
    gi_scene::direct_lighting_changes changes;
    changes.all = !has_previous_lighting_inputs_ || gi_scene.has_global_lighting_change() ||
                  (experiment_flags_ & gi_pass::experiment_no_direct_page_skip) != 0u;
    // A canopy that changed dims the lights through its box, as an occluder that moved there would.
    changes.occluders = std::move(canopy_changes_);
    canopy_changes_.clear();
    // The lights, matched by entity: a changed, added or removed directional light relights everything, a local light
    // its reach before and after.
    const auto& light_buffer = gi_scene.get_light_buffer();
    const std::vector<float>& lights = light_buffer.get_light_data();
    const std::vector<entt::entity>& light_entities = light_buffer.get_light_entities();
    const size_t record = size_t(gpu_light_buffer::light_vec4_stride) * 4u;
    const auto is_directional = [](const float* light)
    {
        return uint32_t(light[3]) == uint32_t(gpu_light_buffer::gpu_light_type::directional);
    };
    const auto reach_box = [](const float* light)
    {
        const math::vec3 position(light[0], light[1], light[2]);
        const math::vec3 range(light[7]);
        return math::bbox(position - range, position + range);
    };
    // A disabled light keeps a zero-intensity record (gpu_light_buffer): it lights nothing.
    const auto is_dark = [](const float* light)
    {
        return light[11] <= 0.0f;
    };
    // A light that lights nothing changes nothing when it comes or goes.
    const auto add_light_change = [&](const float* light)
    {
        if(is_dark(light))
        {
            return;
        }
        if(is_directional(light))
        {
            changes.all = true;
            return;
        }
        changes.regions.push_back(reach_box(light));
    };
    previous_light_records_.clear();
    for(size_t i = 0; i < previous_light_entities_.size(); ++i)
    {
        previous_light_records_[previous_light_entities_[i]] = i * record;
    }
    for(size_t i = 0; i < light_entities.size() && (i + 1) * record <= lights.size() && !changes.all; ++i)
    {
        const float* light = lights.data() + i * record;
        const auto found = previous_light_records_.find(light_entities[i]);
        if(found == previous_light_records_.end())
        {
            add_light_change(light);
            continue;
        }
        const float* previous = previous_lights_.data() + found->second;
        previous_light_records_.erase(found);
        if(std::equal(light, light + record, previous))
        {
            continue;
        }
        add_light_change(previous);
        add_light_change(light);
    }
    for(const auto& [entity, base] : previous_light_records_)
    {
        if(changes.all)
        {
            break;
        }
        add_light_change(previous_lights_.data() + base);
    }
    for(size_t base = 0; base + record <= lights.size(); base += record)
    {
        const float* light = lights.data() + base;
        if(is_dark(light))
        {
            continue;
        }
        gi_scene::light_reach reach;
        reach.is_directional = is_directional(light);
        reach.direction = -math::vec3(light[4], light[5], light[6]);
        reach.position = math::vec3(light[0], light[1], light[2]);
        reach.range = light[7];
        changes.lights.push_back(reach);
    }
    previous_lights_ = lights;
    previous_light_entities_ = light_entities;
    // The sun's cloud shadow: a new map relights every page a directional light reaches.
    const bool has_directional = std::any_of(changes.lights.begin(),
                                             changes.lights.end(),
                                             [](const gi_scene::light_reach& reach)
                                             {
                                                 return reach.is_directional;
                                             });
    changes.all = changes.all || (has_directional && cloud_shadow_.signature != previous_cloud_signature_);
    previous_cloud_signature_ = cloud_shadow_.signature;
    // The terrains' sun shadow map: so does a new one, as when the sun turns, and while a terrain is sculpted at the
    // map's grid pace (TERRAIN_SUN_SHADOW_GRID_FRAMES).
    changes.all = changes.all || (has_directional && terrain_shadow_.serial != previous_terrain_shadow_serial_);
    previous_terrain_shadow_serial_ = terrain_shadow_.serial;
    // The sun's card shadows from the meshes' own fields or from the global one: a switch relights every page, also
    // when the mask's programs or the sun's record become ready after pages were lit without them.
    const entt::entity mask_sun = get_mask_sun(light_buffer);
    changes.all = changes.all || mask_sun != previous_mask_sun_;
    previous_mask_sun_ = mask_sun;
    // The distance fields the viewers light with: what each level recomposed since the last update. A partial
    // recompose rewrote its boxes (each changed instance's reach), a full one or a moved level every voxel. A field
    // first seen (a new camera, or a camera whose field started over) relights everything; the fields of cameras gone
    // are forgotten.
    std::unordered_map<const void*, std::array<uint64_t, global_sdf_clipmap::level_count>> serials;
    for(const void* key : scheduled_viewers_)
    {
        const viewer_record& viewer = viewers_.at(key);
        if(!viewer.has_field)
        {
            continue;
        }
        const auto previous = previous_compose_serials_.find(key);
        changes.all = changes.all || previous == previous_compose_serials_.end();
        auto& current = serials[key];
        for(uint32_t level = 0; level < global_sdf_clipmap::level_count; ++level)
        {
            const field_level_record& lvl = viewer.field_levels[level];
            const uint64_t serial = lvl.compose_serial;
            const uint64_t previous_serial = previous != previous_compose_serials_.end() ? previous->second[level] : 0u;
            current[level] = serial;
            if(serial == previous_serial)
            {
                continue;
            }
            // Only the last recompose's boxes are known: two since the last update leave the first one's unseen.
            const bool is_single_partial = lvl.is_unscrolled_partial && serial == previous_serial + 1u;
            changes.all = changes.all || !is_single_partial;
            changes.occluders.insert(changes.occluders.end(), lvl.boxes.begin(), lvl.boxes.end());
        }
    }
    previous_compose_serials_ = std::move(serials);
    changes.all = changes.all || changes.occluders.size() > max_direct_occluder_changes ||
                  changes.occluders.size() * changes.lights.size() > max_direct_occluder_tests;
    has_previous_lighting_inputs_ = true;
    if(changes.all)
    {
        changes.regions.clear();
        changes.occluders.clear();
    }
    return changes;
}

auto gi_surface_cache::gate_instance_values(uint64_t identity, uint64_t capture_revision, uint64_t direct_revision)
    -> gated_revisions
{
    auto [found, is_new] = instance_values_gates_.try_emplace(identity);
    auto& gate = found->second;
    gate.seen_update = update_count_;
    // A source seen for the first time captures its values as they are. The direct aspects are a part of the
    // capture's, so they move only when the capture's do.
    if(is_new ||
       (gate.revision != capture_revision && update_count_ - gate.taken_update >= instance_values_recapture_updates))
    {
        gate.revision = capture_revision;
        gate.direct_revision = direct_revision;
        gate.taken_update = update_count_;
    }
    return {gate.revision, gate.direct_revision};
}

void gi_surface_cache::drop_unseen_instance_values_gates()
{
    if(update_count_ % instance_values_gate_sweep_updates != 0u)
    {
        return;
    }
    for(auto it = instance_values_gates_.begin(); it != instance_values_gates_.end();)
    {
        if(update_count_ - it->second.seen_update > instance_values_gate_sweep_updates)
        {
            it = instance_values_gates_.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void gi_surface_cache::update(const surface_cache_system& gi_scene,
                              uint64_t frame,
                              const gi_settings::scene_settings& view_settings,
                              const gi_project_settings& project_settings)
{
    APP_SCOPE_PERF("GI/Surface Cache Update");
    const bool has_started_over = scene_.apply_settings(make_scene_settings(project_settings)) || !has_targets();
    const gi_pass::radiosity_layout wanted_layout =
        gi_pass::get_radiosity_layout(view_settings.lighting_quality, project_settings.global_illumination_quality);
    const gi_pass::radiosity_layout layout = fit_radiosity_layout(wanted_layout, scene_.get_settings().atlas_size);
    if(layout != wanted_layout && !has_warned_radiosity_layout_)
    {
        has_warned_radiosity_layout_ = true;
        APPLOG_WARNING("[GI] Radiosity probes of {0} x {0} rays pass this device's largest texture, so they trace "
                       "{1} x {1} rays.",
                       wanted_layout.hemisphere_resolution,
                       layout.hemisphere_resolution);
    }
    if(has_started_over)
    {
        // The first update, or the scene started over: new, unlit atlases at the current sizes.
        radiosity_layout_ = layout;
        create_targets();
        is_lit_ = false;
    }
    ensure_radiosity_targets(layout);
    const auto& gi_sources = gi_scene.get_gi_sources();
    experiment_flags_ = gi_scene.get_experiment_flags();
    card_bias_scale_ = (experiment_flags_ & experiment_fixed_card_tolerance) != 0u
                           ? fixed_card_tolerance_extent / gi::GI_GLOBAL_SDF_EXTENT
                           : 1.0f;
    sources_.clear();
    sources_.reserve(gi_sources.size());
    const auto& instances = gi_scene.get_instances();
    for(const auto& src : gi_sources)
    {
        // Only the aspects a capture reads (render_interest): a roughness or AO edit keeps the cards.
        uint64_t material_key = 0;
        uint64_t material_direct_key = 0;
        if(const auto* mat = src.material.get())
        {
            const uint64_t identity_key = uint64_t(reinterpret_cast<uintptr_t>(mat)) * material_key_multiplier;
            const auto gated =
                gate_instance_values(src.identity,
                                     mat->get_instance_values_revision(render_interest::gi_card_capture),
                                     mat->get_instance_values_revision(render_interest::gi_card_direct));
            // A texture that loads or reloads changes the capture without an edit (material::get_content_version).
            material_key = identity_key ^
                           ((mat->get_state_revision(render_interest::gi_card_capture) +
                             mat->get_content_version(render_interest::gi_card_capture)) *
                            state_revision_multiplier) ^
                           (gated.capture * instance_values_revision_multiplier);
            material_direct_key = identity_key ^
                                  ((mat->get_state_revision(render_interest::gi_card_direct) +
                                    mat->get_content_version(render_interest::gi_card_direct)) *
                                   state_revision_multiplier) ^
                                  (gated.direct * instance_values_revision_multiplier);
        }
        // What else the capture reads (a terrain's layers) changes both: the colour and the normals the direct lighting
        // reads.
        material_key ^= src.surface_key;
        material_direct_key ^= src.surface_key;
        sources_.push_back({src.identity,
                            src.instance_index,
                            src.cards,
                            src.local_to_world,
                            instances[src.instance_index].is_emissive_light_source,
                            material_key,
                            material_direct_key});
    }
    drop_unseen_instance_values_gates();
    scene_.set_hold_resident_resolutions((experiment_flags_ & experiment_hold_card_resolution) != 0u);
    // The reflections' feedback of a few frames ago asks for this frame's hi-res pages.
    uses_hi_res_pages_ = project_settings.hi_res_reflection_pages &&
                         (experiment_flags_ & gi_pass::experiment_no_hi_res_pages) == 0u;
    scene_.set_hi_res_pages_enabled(uses_hi_res_pages_);
    uint64_t feedback_revision = 0;
    uint32_t feedback_min_hits = 0;
    uint32_t feedback_samples = 0;
    if(feedback_.take(feedback_elements_, feedback_revision, feedback_min_hits, feedback_samples))
    {
        scene_.set_feedback(feedback_elements_, feedback_revision, feedback_min_hits, feedback_samples);
    }
    scene_.set_card_residency_without_group_gate((experiment_flags_ & experiment_card_residency_without_group_gate) != 0u);
    scene_.set_view_settings(view_settings);
    const std::vector<gi_scene::viewer> viewers = schedule_viewers(frame);
    scene_.update(sources_, uint32_t(gi_scene.get_instances().size()), viewers);
    scene_.invalidate_direct_lighting(collect_direct_lighting_changes(gi_scene));
    scene_.schedule_lighting(viewers);
    upload_scene_table();
    upload_vec4_table(resample_table_buffer_, scene_.get_resample_table());
    build_copy_tiles();
    build_light_tiles();
    reallocated_since_log_ += scene_.get_stats().reallocated;
    if((++update_count_ % stats_log_period) == 0u)
    {
        const auto& st = scene_.get_stats();
        const gi_surface_cache_feedback::stats feedback_stats = feedback_.take_stats();
        APPLOG_TRACE("[GI] surface cache: {} cards, {} resident, pages {} / {}, desired texels {}, "
                    "captures {}, downgraded {}, reallocated {} in {} frames, lit tiles {} direct (cut bucket {}, {} pages due) / "
                    "{} radiosity (cut bucket {}), hi-res pages {} ({} asked for), feedback frames {} restarts {} "
                    "readbacks {} elements {} max hits {}",
                    st.cards,
                    st.resident_cards,
                    st.pages_used,
                    st.pages_total,
                    st.texels_desired,
                    st.captures,
                    st.downgraded,
                    reallocated_since_log_,
                    stats_log_period,
                    st.lit_tiles[gi_scene::lighting_direct],
                    st.cut_bucket[gi_scene::lighting_direct],
                    st.direct_dirty_pages,
                    st.lit_tiles[gi_scene::lighting_radiosity],
                    st.cut_bucket[gi_scene::lighting_radiosity],
                    st.hi_res_pages,
                    st.hi_res_requests,
                    feedback_stats.frames,
                    feedback_stats.restarts,
                    feedback_stats.readbacks,
                    feedback_stats.elements,
                    feedback_stats.max_hits);
        reallocated_since_log_ = 0;
    }
}

void gi_surface_cache::upload_scene_table()
{
    APP_SCOPE_PERF("GI/Upload Scene Table");
    // The buffer keeps the last upload while the scene's tables are unchanged.
    if(bgfx::isValid(scene_buffer_) && uploaded_tables_revision_ == scene_.get_tables_revision())
    {
        return;
    }
    uploaded_tables_revision_ = scene_.get_tables_revision();
    // One buffer: cards, then the page table, then the per-instance card ranges.
    const auto& cards = scene_.get_card_table();
    const auto& pages = scene_.get_page_table();
    const auto& instances = scene_.get_instance_table();
    std::vector<math::vec4> table;
    table.reserve(cards.size() + pages.size() + instances.size());
    table.insert(table.end(), cards.begin(), cards.end());
    table.insert(table.end(), pages.begin(), pages.end());
    table.insert(table.end(), instances.begin(), instances.end());
    page_table_base_ = uint32_t(cards.size());
    instance_table_base_ = uint32_t(cards.size() + pages.size());
    upload_vec4_table(scene_buffer_, table);
}

void gi_surface_cache::build_copy_tiles()
{
    APP_SCOPE_PERF("GI/Copy Tiles");
    std::vector<math::vec4> table;
    std::vector<float> words;
    const bool resamples = (experiment_flags_ & experiment_no_lighting_resample) == 0u;
    has_resample_ = false;
    const auto& cards = scene_.get_card_table();
    const auto& captures = scene_.get_captures();
    table.reserve(captures.size() * copy_page_stride);
    for(uint32_t page = 0; page < uint32_t(captures.size()); ++page)
    {
        const auto& cap = captures[page];
        const int32_t resample_card = resamples ? cap.resample_card : -1;
        // A page refreshed in place keeps its lighting where it is (cs_gi_card_copy.eshader), the experiment or not:
        // only reallocations resample.
        has_resample_ = has_resample_ || resample_card >= 0;
        // The card's world axes (the card table's rows 1-3, gi_surface_cache.sh GiLoadCard): the copy stores
        // normals in them.
        const size_t card_row = size_t(cap.card_index) * gi_scene::card_stride;
        const math::vec3 axis_x(cards[card_row + 1]);
        const math::vec3 axis_y(cards[card_row + 2]);
        const math::vec3 axis_z(cards[card_row + 3]);
        table.emplace_back(float(cap.capture_offset.x),
                           float(cap.capture_offset.y),
                           float(cap.atlas_offset.x),
                           float(cap.atlas_offset.y));
        table.push_back(cap.card_uv_rect);
        table.emplace_back(0.0f, 0.0f, float(cap.size.x), float(cap.size.y));
        table.emplace_back(float(resample_card), axis_x.x, axis_x.y, axis_x.z);
        table.emplace_back(axis_y, cap.keeps_lighting ? 1.0f : 0.0f);
        table.emplace_back(axis_z, 0.0f);
        append_tile_words(words, page, cap.size);
    }
    copy_tile_count_ = uint32_t(words.size());
    copy_tile_words_base_ = append_tile_words_table(table, words);
    upload_vec4_table(copy_tile_buffer_, table);
}

void gi_surface_cache::build_light_tiles()
{
    APP_SCOPE_PERF("GI/Light Tiles");
    std::vector<math::vec4> table;
    std::vector<float> words;
    const auto& pages = scene_.get_resident_pages();
    const auto viewer_count = uint32_t(scheduled_viewers_.size());
    // Each viewer's pages in one run of tile words, per context.
    const auto append_context = [&](gi_scene::lighting_context context, std::vector<tile_range>& ranges)
    {
        ranges.assign(viewer_count, tile_range{});
        for(uint32_t viewer = 0; viewer < viewer_count; ++viewer)
        {
            ranges[viewer].first = uint32_t(words.size());
            for(const auto& lit : scene_.get_lit_pages(context))
            {
                if(lit.viewer != viewer)
                {
                    continue;
                }
                const auto& page = pages[lit.resident_page];
                const auto record = uint32_t(table.size() / light_page_stride);
                append_light_page(table, lit.update_index, page);
                append_tile_words(words, record, page.size);
            }
            ranges[viewer].count = uint32_t(words.size()) - ranges[viewer].first;
        }
    };
    append_context(gi_scene::lighting_direct, direct_ranges_);
    const auto direct_tiles = uint32_t(words.size());
    direct_tile_count_ = direct_tiles;
    append_context(gi_scene::lighting_radiosity, radiosity_ranges_);
    const uint32_t radiosity_tiles = uint32_t(words.size()) - direct_tiles;
    light_tile_words_base_ = append_tile_words_table(table, words);
    radiosity_page_words_base_ = -1;
    if(radiosity_tiles > 0u && (experiment_flags_ & gi_pass::experiment_page_bound_radiosity) == 0u)
    {
        std::vector<float> page_indices;
        scene_.get_page_radiosity_indices(page_indices);
        radiosity_page_words_base_ = int32_t(append_tile_words_table(table, page_indices));
    }
    upload_vec4_table(light_tile_buffer_, table);
}

auto gi_surface_cache::compute_capture_view(const gi_scene::capture& cap) const -> capture_view
{
    const auto& cards = scene_.get_card_table();
    const size_t base = size_t(cap.card_index) * gi_scene::card_stride;
    const math::vec3 origin(cards[base + 0]);
    const math::vec3 axis_x(cards[base + 1]);
    const math::vec3 axis_y(cards[base + 2]);
    const math::vec3 axis_z(cards[base + 3]);
    const math::vec3 extent(cards[base + 1].w, cards[base + 2].w, cards[base + 3].w);
    // The page's card-local rectangle: u along +axis_x, v along -axis_y (card_uv = (0.5, -0.5) x / extent + 0.5).
    const float x0 = (2.0f * cap.card_uv_rect.x - 1.0f) * extent.x;
    const float x1 = (2.0f * cap.card_uv_rect.z - 1.0f) * extent.x;
    const float y_top = (1.0f - 2.0f * cap.card_uv_rect.y) * extent.y;
    const float y_bottom = (1.0f - 2.0f * cap.card_uv_rect.w) * extent.y;
    const float cx = 0.5f * (x0 + x1);
    const float cy = 0.5f * (y_top + y_bottom);
    const float hx = std::max(0.5f * (x1 - x0), 1e-6f);
    const float hy = std::max(0.5f * (y_top - y_bottom), 1e-6f);
    const float ez = std::max(extent.z, 1e-6f);
    // The card's clip space: tile.x = (q.x - cx) / hx, tile.y = (q.y - cy) / hy, depth = (ez - q.z) / (2 ez), with
    // q = card-local position: depth 0 at the card's front plane, 1 at its back.
    // One pass draws every capture (deferred::capture_gi_cards), so the transform also places the tile in the
    // capture atlas: x = tile.x w / W + (2 left + w) / W - 1, y = tile.y h / H + 1 - (2 top + h) / H with the first row
    // at the top. The copy reads the captures by texel (cs_gi_card_copy.eshader).
    const auto atlas = capture_target_->get_size();
    const float atlas_width = float(atlas.width);
    const float atlas_height = float(atlas.height);
    const float tile_left = float(cap.capture_offset.x);
    const float tile_top = float(cap.capture_offset.y);
    const float tile_width = float(cap.size.x);
    const float tile_height = float(cap.size.y);
    const float scale_x = tile_width / atlas_width;
    const float scale_y = tile_height / atlas_height;
    const float offset_x = (2.0f * tile_left + tile_width) / atlas_width - 1.0f;
    const float offset_y = 1.0f - (2.0f * tile_top + tile_height) / atlas_height;
    const math::vec3 row_x = axis_x / hx * scale_x;
    const math::vec3 row_y = axis_y / hy * scale_y;
    const math::vec3 row_z = -axis_z / (2.0f * ez);
    math::mat4 m(0.0f);
    for(int c = 0; c < 3; ++c)
    {
        m[c][0] = row_x[c];
        m[c][1] = row_y[c];
        m[c][2] = row_z[c];
    }
    m[3][0] = -(math::dot(origin, axis_x) + cx) / hx * scale_x + offset_x;
    m[3][1] = -(math::dot(origin, axis_y) + cy) / hy * scale_y + offset_y;
    m[3][2] = (ez + math::dot(origin, axis_z)) / (2.0f * ez);
    m[3][3] = 1.0f;
    capture_view view;
    view.view_proj = m;
    view.orientation = math::determinant(math::mat3(m)) < 0.0f ? -1.0f : 1.0f;
    view.far_eye = origin + axis_z * capture_far_eye_distance;
    const int32_t left = int32_t(cap.capture_offset.x);
    const int32_t width = int32_t(cap.size.x);
    const int32_t height = int32_t(cap.size.y);
    const int32_t top = int32_t(cap.capture_offset.y);
    view.scissor = irect32_t(left, top, left + width, top + height);
    return view;
}

void gi_surface_cache::copy_captures()
{
    if(copy_tile_count_ == 0 || !begin_programs() || !has_targets())
    {
        return;
    }
    APP_SCOPE_PERF("GI/Card Copy");
    if(has_resample_)
    {
        resample_lighting();
    }
    gfx::render_pass pass("GI/Card Copy");
    bind_atlas_image(0, albedo_atlas_, bgfx::Access::Write, bgfx::TextureFormat::RGBA8);
    bind_atlas_image(1, normal_atlas_, bgfx::Access::Write, normal_atlas_format);
    bind_atlas_image(2, emissive_atlas_, bgfx::Access::Write, lighting_atlas_format);
    bind_atlas_image(3, depth_atlas_, bgfx::Access::Write, depth_atlas_format);
    bind_atlas_image(4, final_atlas_, bgfx::Access::Write, final_atlas_format);
    // Direct and indirect read-write: a page refreshed in place reads its own lighting back for the final lighting.
    bind_atlas_image(5, indirect_atlas_, bgfx::Access::ReadWrite, get_bounce_atlas_format());
    bind_atlas_image(6, radiosity_frames_, bgfx::Access::Write, bgfx::TextureFormat::R32F);
    bind_atlas_image(7, direct_atlas_, bgfx::Access::ReadWrite, get_bounce_atlas_format());
    gfx::set_texture(uniforms_.s_gi_capture_rt0, 8, capture_target_->get_texture(0));
    gfx::set_texture(uniforms_.s_gi_capture_rt1, 9, capture_target_->get_texture(1));
    gfx::set_texture(uniforms_.s_gi_capture_rt2, 10, capture_target_->get_texture(2));
    gfx::set_texture(uniforms_.s_gi_capture_depth, 11, capture_target_->get_texture(4));
    gfx::set_texture(uniforms_.s_gi_resample_direct, 12, resample_direct_);
    gfx::set_texture(uniforms_.s_gi_resample_indirect, 13, resample_indirect_);
    gfx::set_texture(uniforms_.s_gi_capture_rt3, 14, capture_target_->get_texture(3));
    bgfx::setBuffer(15, copy_tile_buffer_, bgfx::Access::Read);
    const math::vec4 params(float(copy_tile_count_), float(copy_tile_words_base_), get_store_frame_index(), 0.0f);
    gfx::set_uniform(uniforms_.u_gi_card_copy, params);
    const math::uvec2 groups = get_copy_dispatch(copy_tile_count_);
    gfx::dispatch(pass.id, copy_program_->native_handle(), groups.x, groups.y, 1);
    copy_program_->end();
}

void gi_surface_cache::resample_lighting()
{
    gfx::render_pass pass("GI/Card Lighting Resample");
    bind_atlas_image(0, resample_direct_, bgfx::Access::Write, bgfx::TextureFormat::RGBA16F);
    bind_atlas_image(1, resample_indirect_, bgfx::Access::Write, bgfx::TextureFormat::RGBA16F);
    gfx::set_texture(uniforms_.s_gi_card_direct, 3, direct_atlas_);
    gfx::set_texture(uniforms_.s_gi_card_indirect, 4, indirect_atlas_);
    gfx::set_texture(uniforms_.s_gi_radiosity_frames, 5, radiosity_frames_);
    bgfx::setBuffer(6, copy_tile_buffer_, bgfx::Access::Read);
    bgfx::setBuffer(7, resample_table_buffer_, bgfx::Access::Read);
    // The resample table is a scene table of the previous allocations: its page entries follow the card records.
    const math::vec4 surface_cache(float(scene_.get_settings().atlas_size),
                                   float(scene_.get_resample_page_base()),
                                   0.0f,
                                   0.0f);
    gfx::set_uniform(uniforms_.u_gi_surface_cache, surface_cache);
    const math::vec4 params(float(copy_tile_count_), float(copy_tile_words_base_), 0.0f, 0.0f);
    gfx::set_uniform(uniforms_.u_gi_card_copy, params);
    const math::uvec2 groups = get_copy_dispatch(copy_tile_count_);
    gfx::dispatch(pass.id, resample_program_->native_handle(), groups.x, groups.y, 1);
    resample_program_->end();
}

auto gi_surface_cache::get_mask_sun(const gpu_light_buffer& lights) -> entt::entity
{
    const bool can_mask = detail_sun_ != entt::null && lights.is_valid() && get_light_record(lights, detail_sun_) >= 0.0f &&
                          begin_program(sun_shadow_program_) && begin_program(lighting_detail_sun_program_);
    return can_mask ? detail_sun_ : entt::null;
}

auto gi_surface_cache::get_card_sun_records(const lighting_inputs& inputs) -> math::vec4
{
    const auto& light_buffer = inputs.gi_scene->get_light_buffer();
    if(!light_buffer.is_valid())
    {
        return math::vec4(-1.0f, -1.0f, 0.0f, 0.0f);
    }
    const float terrain_sun = terrain_shadow_.map ? get_light_record(light_buffer, terrain_shadow_.sun) : -1.0f;
    const entt::entity mask_sun = get_mask_sun(light_buffer);
    const float detail_sun = mask_sun != entt::null ? get_light_record(light_buffer, mask_sun) : -1.0f;
    return math::vec4(terrain_sun, detail_sun, 0.0f, 0.0f);
}

auto gi_surface_cache::prepare_sun_shadow_mask(const math::vec4& card_sun) -> bool
{
    if(card_sun.y < 0.0f || direct_tile_count_ == 0u)
    {
        return false;
    }
    if(direct_tile_count_ > sun_shadow_buffer_tiles_)
    {
        gi_pass::destroy_handle(sun_shadow_buffer_);
        sun_shadow_buffer_tiles_ = std::max(std::bit_ceil(direct_tile_count_), sun_shadow_min_buffer_tiles);
        sun_shadow_buffer_ = gi_pass::make_uint_buffer(sun_shadow_buffer_tiles_ * sun_shadow_tile_words);
    }
    return bgfx::isValid(sun_shadow_buffer_);
}

void gi_surface_cache::dispatch_sun_shadow(const lighting_inputs& inputs,
                                           const math::vec4& card_sun,
                                           uint32_t first,
                                           uint32_t count)
{
    const auto& light_buffer = inputs.gi_scene->get_light_buffer();
    gfx::render_pass pass("GI/Card Sun Shadow");
    // cs_gi_card_sun_shadow.eshader's stages: the placed fields at 0-3 and 12 (surface_cache_system::bind_sdf_instances).
    inputs.gi_scene->bind_sdf_instances(uniforms_.s_sdf_atlas, uniforms_.u_sdf_grid_params, uniforms_.u_sdf_params);
    gfx::set_texture(uniforms_.s_gi_card_normal, 4, normal_atlas_);
    bgfx::setBuffer(5, light_buffer.get_buffer(), bgfx::Access::Read);
    gfx::set_uniform(uniforms_.u_gpu_light_params, math::vec4(float(light_buffer.get_light_count()), 0.0f, 0.0f, 0.0f));
    bgfx::setBuffer(6, sun_shadow_buffer_, bgfx::Access::Write);
    gfx::set_texture(uniforms_.s_gi_card_depth, 7, depth_atlas_);
    bgfx::setBuffer(8, light_tile_buffer_, bgfx::Access::Read);
    bgfx::setBuffer(9, scene_buffer_, bgfx::Access::Read);
    // The terrains' map, when it is of this sun.
    constexpr uint8_t terrain_shadow_stage = 15;
    gfx::set_uniform(uniforms_.u_terrain_sun_shadow, terrain_shadow_.params.data(), uint16_t(terrain_shadow_.params.size()));
    gfx::set_texture(uniforms_.s_terrain_sun_shadow,
                     terrain_shadow_stage,
                     card_sun.x >= 0.0f ? terrain_shadow_.map : default_textures::get().white_texture());
    gfx::set_uniform(uniforms_.u_gi_card_sun, card_sun);
    gfx::set_uniform(uniforms_.u_gi_surface_cache, get_surface_cache_params());
    const math::vec4 lighting(float(first), float(count), float(light_tile_words_base_), get_store_frame_index());
    gfx::set_uniform(uniforms_.u_gi_card_lighting, lighting);
    gfx::dispatch(pass.id, sun_shadow_program_->native_handle(), count, 1, 1);
    sun_shadow_program_->end();
}

void gi_surface_cache::dispatch_direct(const lighting_inputs& inputs,
                                       const math::vec4& card_sun,
                                       bool reads_sun_shadow_mask,
                                       uint32_t first,
                                       uint32_t count)
{
    const auto& clipmap_gpu = inputs.view_cache->get_clipmap_gpu();
    const auto& light_buffer = inputs.gi_scene->get_light_buffer();
    const auto& program = reads_sun_shadow_mask ? lighting_detail_sun_program_ : lighting_program_;
    gfx::render_pass pass("GI/Card Direct Lighting");
    bind_atlas_image(0, direct_atlas_, bgfx::Access::Write, get_bounce_atlas_format());
    bind_atlas_image(1, final_atlas_, bgfx::Access::Write, final_atlas_format);
    gfx::set_texture(uniforms_.s_gi_card_albedo, 11, albedo_atlas_);
    gfx::set_texture(uniforms_.s_gi_card_emissive, 12, emissive_atlas_);
    gfx::set_texture(uniforms_.s_gi_card_indirect, 13, indirect_atlas_);
    gfx::set_texture(uniforms_.s_gi_card_normal, 3, normal_atlas_);
    gfx::set_texture(uniforms_.s_sdf_clipmap, 4, clipmap_gpu.get_texture());
    gfx::set_texture(uniforms_.s_sdf_clipmap_coverage, 10, gi_pass::get_sdf_coverage(clipmap_gpu, experiment_flags_));
    gfx::set_texture(uniforms_.s_sdf_clipmap_mip, 14, clipmap_gpu.get_mip_texture());
    if(light_buffer.is_valid())
    {
        bgfx::setBuffer(5, light_buffer.get_buffer(), bgfx::Access::Read);
    }
    const math::vec4 light_params(light_buffer.is_valid() ? float(light_buffer.get_light_count()) : 0.0f,
                                  0.0f,
                                  0.0f,
                                  0.0f);
    gfx::set_uniform(uniforms_.u_gpu_light_params, light_params);
    gfx::set_texture(uniforms_.s_gi_card_depth, 7, depth_atlas_);
    gfx::set_texture(uniforms_.s_cloudShadow,
                     2,
                     cloud_shadow_.map ? cloud_shadow_.map : default_textures::get().white_texture());
    gfx::set_uniform(uniforms_.u_cloudShadow, cloud_shadow_.placement);
    gfx::set_uniform(uniforms_.u_cloudShadow2, cloud_shadow_.layer);
    // cs_gi_card_lighting.eshader's GI_CANOPY_STAGE.
    constexpr uint8_t canopy_stage = 6;
    uniforms_.canopy.bind(canopy_stage, inputs.canopy, experiment_flags_);
    // The scene's sun, by its record, reads the terrains' sun shadow map, or in the detail_sun variant the sun shadow
    // mask, on the last of the 16 compute binding stages: the card lighting binds every one.
    constexpr uint8_t sun_shadow_stage = 15;
    gfx::set_uniform(uniforms_.u_gi_card_sun, card_sun);
    if(reads_sun_shadow_mask)
    {
        bgfx::setBuffer(sun_shadow_stage, sun_shadow_buffer_, bgfx::Access::Read);
    }
    else
    {
        gfx::set_uniform(uniforms_.u_terrain_sun_shadow,
                         terrain_shadow_.params.data(),
                         uint16_t(terrain_shadow_.params.size()));
        gfx::set_texture(uniforms_.s_terrain_sun_shadow,
                         sun_shadow_stage,
                         card_sun.x >= 0.0f ? terrain_shadow_.map : default_textures::get().white_texture());
    }
    bgfx::setBuffer(8, light_tile_buffer_, bgfx::Access::Read);
    bgfx::setBuffer(9, scene_buffer_, bgfx::Access::Read);
    gfx::set_uniform(uniforms_.u_sdf_clipmap_levels, clipmap_gpu.get_level_params(), global_sdf_clipmap::level_count);
    gfx::set_uniform(uniforms_.u_sdf_clipmap_params, clipmap_gpu.get_sampling_params());
    gfx::set_uniform(uniforms_.u_gi_surface_cache, get_surface_cache_params());
    const math::vec4 lighting(float(first), float(count), float(light_tile_words_base_), get_store_frame_index());
    gfx::set_uniform(uniforms_.u_gi_card_lighting, lighting);
    gfx::dispatch(pass.id, program->native_handle(), count, 1, 1);
    program->end();
}

void gi_surface_cache::dispatch_radiosity(const lighting_inputs& inputs, uint32_t first, uint32_t count)
{
    const auto& clipmap_gpu = inputs.view_cache->get_clipmap_gpu();
    const math::vec4 lighting(float(first), float(count), float(light_tile_words_base_), get_store_frame_index());
    const auto& environment =
        inputs.environment_sh ? inputs.environment_sh : default_textures::get().black_texture();
    // The probes' layout (gi_radiosity_common.sh): a tile's rays in groups of radiosity_group_threads for the trace,
    // as many whole probes per group as fit for the filter.
    const auto& layout = radiosity_layout_;
    const math::vec4 radiosity(radiosity_max_ray_intensity / std::max(inputs.view_exposure.value, 1e-6f),
                               float(layout.probe_spacing),
                               float(layout.hemisphere_resolution),
                               float(radiosity_page_words_base_));
    const uint32_t probes_per_axis = tile_size / layout.probe_spacing;
    const uint32_t probes_per_tile = probes_per_axis * probes_per_axis;
    const uint32_t rays_per_probe = layout.hemisphere_resolution * layout.hemisphere_resolution;
    const uint32_t trace_groups_per_tile =
        gi_pass::divide_round_up(probes_per_tile * rays_per_probe, radiosity_group_threads);
    const uint32_t probes_per_filter_group = std::max(radiosity_group_threads / rays_per_probe, 1u);
    const uint32_t filter_groups_per_tile = gi_pass::divide_round_up(probes_per_tile, probes_per_filter_group);
    {
        gfx::render_pass pass("GI/Radiosity Trace");
        bind_atlas_image(0, radiosity_trace_atlas_, bgfx::Access::Write, lighting_atlas_format);
        gfx::set_texture(uniforms_.s_gi_card_depth, 1, depth_atlas_);
        gfx::set_texture(uniforms_.s_gi_card_normal, 2, normal_atlas_);
        gfx::set_texture(uniforms_.s_gi_env_sh, 3, environment);
        gfx::set_texture(uniforms_.s_sdf_clipmap, 4, clipmap_gpu.get_texture());
        gfx::set_texture(uniforms_.s_sdf_clipmap_coverage, 10, gi_pass::get_sdf_coverage(clipmap_gpu, experiment_flags_));
        gfx::set_texture(uniforms_.s_sdf_clipmap_mip, 9, clipmap_gpu.get_mip_texture());
        bgfx::setBuffer(5, light_tile_buffer_, bgfx::Access::Read);
        bgfx::setBuffer(6, scene_buffer_, bgfx::Access::Read);
        gfx::set_texture(uniforms_.s_gi_card_final, 7, final_atlas_);
        inputs.object_grid->bind(8, card_bias_scale_);
        // cs_gi_radiosity_trace.eshader's GI_CANOPY_STAGE.
        constexpr uint8_t canopy_stage = 12;
        uniforms_.canopy.bind(canopy_stage, inputs.canopy, experiment_flags_);
        gfx::set_uniform(uniforms_.u_sdf_clipmap_levels, clipmap_gpu.get_level_params(), global_sdf_clipmap::level_count);
        gfx::set_uniform(uniforms_.u_sdf_clipmap_params, clipmap_gpu.get_sampling_params());
        gfx::set_uniform(uniforms_.u_gi_surface_cache, get_surface_cache_params());
        gfx::set_uniform(uniforms_.u_gi_card_lighting, lighting);
        gfx::set_uniform(uniforms_.u_gi_radiosity, radiosity);
        inputs.view_exposure.bind();
        gfx::dispatch(pass.id, radiosity_trace_program_->native_handle(), count, trace_groups_per_tile, 1);
        radiosity_trace_program_->end();
    }
    {
        gfx::render_pass pass("GI/Radiosity Filter SH");
        bind_atlas_image(0, radiosity_sh_r_, bgfx::Access::Write, bgfx::TextureFormat::RGBA16F);
        bind_atlas_image(1, radiosity_sh_g_, bgfx::Access::Write, bgfx::TextureFormat::RGBA16F);
        bind_atlas_image(2, radiosity_sh_b_, bgfx::Access::Write, bgfx::TextureFormat::RGBA16F);
        gfx::set_texture(uniforms_.s_gi_radiosity_trace, 3, radiosity_trace_atlas_);
        gfx::set_texture(uniforms_.s_gi_card_depth, 4, depth_atlas_);
        gfx::set_texture(uniforms_.s_gi_card_normal, 5, normal_atlas_);
        bgfx::setBuffer(6, light_tile_buffer_, bgfx::Access::Read);
        bgfx::setBuffer(7, scene_buffer_, bgfx::Access::Read);
        gfx::set_uniform(uniforms_.u_gi_surface_cache, get_surface_cache_params());
        gfx::set_uniform(uniforms_.u_gi_card_lighting, lighting);
        gfx::set_uniform(uniforms_.u_gi_radiosity, radiosity);
        gfx::dispatch(pass.id, radiosity_sh_program_->native_handle(), count, filter_groups_per_tile, 1);
        radiosity_sh_program_->end();
    }
    {
        gfx::render_pass pass("GI/Radiosity Integrate");
        bind_atlas_image(0, indirect_atlas_, bgfx::Access::ReadWrite, get_bounce_atlas_format());
        bind_atlas_image(1, final_atlas_, bgfx::Access::Write, final_atlas_format);
        bind_atlas_image(2, radiosity_frames_, bgfx::Access::ReadWrite, bgfx::TextureFormat::R32F);
        gfx::set_texture(uniforms_.s_gi_card_depth, 3, depth_atlas_);
        gfx::set_texture(uniforms_.s_gi_card_normal, 4, normal_atlas_);
        gfx::set_texture(uniforms_.s_gi_card_albedo, 5, albedo_atlas_);
        gfx::set_texture(uniforms_.s_gi_card_emissive, 6, emissive_atlas_);
        gfx::set_texture(uniforms_.s_gi_card_direct, 7, direct_atlas_);
        gfx::set_texture(uniforms_.s_gi_radiosity_sh_r, 8, radiosity_sh_r_);
        gfx::set_texture(uniforms_.s_gi_radiosity_sh_g, 9, radiosity_sh_g_);
        gfx::set_texture(uniforms_.s_gi_radiosity_sh_b, 10, radiosity_sh_b_);
        bgfx::setBuffer(11, light_tile_buffer_, bgfx::Access::Read);
        bgfx::setBuffer(12, scene_buffer_, bgfx::Access::Read);
        gfx::set_uniform(uniforms_.u_gi_surface_cache, get_surface_cache_params());
        gfx::set_uniform(uniforms_.u_gi_card_lighting, lighting);
        gfx::set_uniform(uniforms_.u_gi_radiosity, radiosity);
        gfx::dispatch(pass.id, radiosity_integrate_program_->native_handle(), count, 1, 1);
        radiosity_integrate_program_->end();
    }
}

void gi_surface_cache::note_canopy(const void* viewer_key, const gi_canopy& canopy)
{
    const bool is_bound = gi_pass::is_canopy_bound(canopy, experiment_flags_);
    const uint64_t revision = is_bound ? canopy.revision : 0u;
    auto& record = viewers_.at(viewer_key);
    if(record.canopy_revision == revision)
    {
        return;
    }
    if(record.canopy_box.is_populated())
    {
        canopy_changes_.push_back(record.canopy_box);
    }
    record.canopy_revision = revision;
    // The box between the canopies' heights: only there do leaves dim a light.
    const float low = math::max(canopy.box_min.y, canopy.canopy_low);
    const float high = math::min(canopy.box_min.y + canopy.box_size.y, canopy.canopy_high);
    const bool has_leaves = is_bound && low <= high;
    record.canopy_box = has_leaves ? math::bbox(math::vec3(canopy.box_min.x, low, canopy.box_min.z),
                                                math::vec3(canopy.box_min.x + canopy.box_size.x, high, canopy.box_min.z + canopy.box_size.z))
                                   : math::bbox{};
    if(record.canopy_box.is_populated())
    {
        canopy_changes_.push_back(record.canopy_box);
    }
}

void gi_surface_cache::light(const lighting_inputs& inputs, const void* viewer_key)
{
    const auto scheduled = std::find(scheduled_viewers_.begin(), scheduled_viewers_.end(), viewer_key);
    if(scheduled == scheduled_viewers_.end())
    {
        return;
    }
    const auto viewer = uint32_t(scheduled - scheduled_viewers_.begin());
    if(!begin_programs() || !has_targets() || inputs.gi_scene == nullptr || inputs.view_cache == nullptr ||
       !inputs.view_cache->get_clipmap_gpu().is_valid() || inputs.object_grid == nullptr ||
       !inputs.object_grid->has_grid())
    {
        return;
    }
    APP_SCOPE_PERF("GI/Card Lighting");
    lit_viewers_[viewer] = 1u;
    note_canopy(viewer_key, inputs.canopy);
    const tile_range& direct = direct_ranges_[viewer];
    const tile_range& radiosity = radiosity_ranges_[viewer];
    if(direct.count + radiosity.count == 0 || (is_lit_ && (experiment_flags_ & experiment_freeze_card_lighting) != 0u))
    {
        return;
    }
    // Direct lighting and its combine first: the radiosity rays see this frame's direct updates. The sun shadow mask
    // of each dispatch's tiles before it.
    const math::vec4 card_sun = get_card_sun_records(inputs);
    const bool reads_sun_shadow_mask = prepare_sun_shadow_mask(card_sun);
    const uint32_t direct_end = direct.first + direct.count;
    for(uint32_t first = direct.first; first < direct_end; first += max_groups_per_dispatch)
    {
        const uint32_t count = std::min(max_groups_per_dispatch, direct_end - first);
        if(reads_sun_shadow_mask)
        {
            dispatch_sun_shadow(inputs, card_sun, first, count);
        }
        dispatch_direct(inputs, card_sun, reads_sun_shadow_mask, first, count);
    }
    const uint32_t radiosity_end = radiosity.first + radiosity.count;
    for(uint32_t first = radiosity.first; first < radiosity_end; first += max_groups_per_dispatch)
    {
        dispatch_radiosity(inputs, first, std::min(max_groups_per_dispatch, radiosity_end - first));
    }
    is_lit_ = true;
}

auto gi_surface_cache::get_debug_values(debug_mode mode) const -> const gfx::texture::ptr&
{
    switch(mode)
    {
        case debug_mode::normals:
            return normal_atlas_;
        case debug_mode::emissive:
            return emissive_atlas_;
        case debug_mode::radiosity_frames:
            return radiosity_frames_;
        default:
            // The sampler is declared for every mode; the others never read it.
            return albedo_atlas_;
    }
}

auto gi_surface_cache::run_debug(const debug_params& params) -> bool
{
    APP_SCOPE_PERF("GI/Surface Cache Debug");
    if(!begin_programs() || !has_targets() || params.output == nullptr || params.cam == nullptr || params.gi_scene == nullptr ||
       params.object_grid == nullptr)
    {
        return false;
    }
    const auto& gi_scene = *params.gi_scene;
    if(!gi_scene.is_enabled() || gi_scene.get_instances().empty())
    {
        return false;
    }
    gfx::render_pass pass("GI/Surface Cache Debug");
    pass.bind(params.output);
    const auto size = params.output->get_size();
    const bool is_tile = !params.tile.empty();
    if(is_tile)
    {
        const auto x = uint16_t(params.tile.left);
        const auto y = uint16_t(params.tile.top);
        const auto width = uint16_t(params.tile.width());
        const auto height = uint16_t(params.tile.height());
        bgfx::setViewRect(pass.id, x, y, width, height);
        bgfx::setViewScissor(pass.id, x, y, width, height);
    }
    pass.set_view_proj(params.cam->get_view(), params.cam->get_projection());
    gi_scene.bind_sdf_instances(uniforms_.s_sdf_atlas, uniforms_.u_sdf_grid_params, uniforms_.u_sdf_params);
    if(params.view_cache != nullptr && params.view_cache->get_clipmap_gpu().is_valid())
    {
        const auto& clipmap_gpu = params.view_cache->get_clipmap_gpu();
        gfx::set_texture(uniforms_.s_sdf_clipmap, 4, clipmap_gpu.get_texture());
        gfx::set_texture(uniforms_.s_sdf_clipmap_coverage, 11, gi_pass::get_sdf_coverage(clipmap_gpu, experiment_flags_));
        gfx::set_uniform(uniforms_.u_sdf_clipmap_levels, clipmap_gpu.get_level_params(), global_sdf_clipmap::level_count);
        gfx::set_uniform(uniforms_.u_sdf_clipmap_params, clipmap_gpu.get_sampling_params());
    }
    else
    {
        gfx::set_texture(uniforms_.s_sdf_clipmap_coverage, 11, default_textures::get().white_texture_3d());
    }
    bgfx::setBuffer(9, scene_buffer_, bgfx::Access::Read);
    gfx::set_texture(uniforms_.s_gi_card_final, 7, final_atlas_);
    gfx::set_texture(uniforms_.s_gi_card_albedo, 8, albedo_atlas_);
    gfx::set_texture(uniforms_.s_gi_card_direct, 5, direct_atlas_);
    gfx::set_texture(uniforms_.s_gi_card_indirect, 6, indirect_atlas_);
    params.object_grid->bind(10, card_bias_scale_);
    gfx::set_uniform(uniforms_.u_gi_surface_cache, get_surface_cache_params());
    gfx::set_texture(uniforms_.s_gi_debug_values, 13, get_debug_values(params.mode));
    if(params.mode == debug_mode::direct_lighting_updates || params.mode == debug_mode::indirect_lighting_updates)
    {
        scene_.get_page_lighting_ages(page_ages_);
        upload_vec4_table(page_ages_buffer_, page_ages_);
    }
    else if(!bgfx::isValid(page_ages_buffer_))
    {
        upload_vec4_table(page_ages_buffer_, {});
    }
    bgfx::setBuffer(14, page_ages_buffer_, bgfx::Access::Read);
    gfx::set_texture(uniforms_.s_gi_env_sh,
                     15,
                     params.environment_sh ? params.environment_sh : default_textures::get().black_texture());
    const math::vec4 debug(float(params.mode), params.max_trace_distance, debug_max_steps, debug_surface_bias);
    gfx::set_uniform(uniforms_.u_gi_debug, debug);
    const uint32_t debug_flags = (params.mode == debug_mode::object_grid ? 1u : 0u) |
                                 ((experiment_flags_ & experiment_show_sdf_coverage) != 0u ? 2u : 0u);
    const math::vec4 debug2(float(size.width) / std::max(float(size.height), 1.0f),
                            params.exposure,
                            float(debug_flags),
                            float(params.tonemapping));
    gfx::set_uniform(uniforms_.u_gi_debug2, debug2);
    const math::vec4 debug3(is_tile ? float(params.tile.width()) : 0.0f,
                            is_tile ? float(params.tile.height()) : 0.0f,
                            float(size.width),
                            float(size.height));
    gfx::set_uniform(uniforms_.u_gi_debug3, debug3);
    auto topology = gfx::clip_quad(1.0f);
    bgfx::setState(topology | BGFX_STATE_DEPTH_TEST_NEVER | BGFX_STATE_WRITE_RGB | BGFX_STATE_BLEND_ALPHA);
    auto& debug_program = *debug_programs_[size_t(get_debug_view(params.mode))];
    bgfx::submit(pass.id, debug_program.native_handle());
    bgfx::setState(BGFX_STATE_DEFAULT);
    debug_program.end();
    bgfx::discard();
    return true;
}

} // namespace unravel
