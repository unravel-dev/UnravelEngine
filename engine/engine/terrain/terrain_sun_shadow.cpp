#include "terrain_sun_shadow.h"

#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/engine.h>
#include <engine/rendering/camera.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/terrain/terrain_renderer.h>

#include <graphics/device_caps.h>
#include <graphics/graphics.h>
#include <graphics/render_pass.h>
#include <logging/logging.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <tuple>

namespace unravel
{

namespace
{
/// Metres above the highest caster and below the lowest that the height grid's camera takes in.
constexpr float GRID_DEPTH_MARGIN = 10.0f;
/// Quads along the edge of a patch the grid draws: the most a terrain draws, so a terrain at a texel's detail takes
/// the fewest instances (about (grid texels / 64)^2), whatever patches its views draw.
constexpr uint32_t GRID_PATCH_QUADS = 64;
/// The stage the sweep reads its source at (fs_terrain_sun_shadow.eshader).
constexpr uint8_t SOURCE_STAGE = 0;
/// The stages the terrain vertex shader's far_canopy variant reads the far canopy's maps at (vs_terrain.eshader).
constexpr uint8_t CANOPY_COLOR_STAGE = 0;
constexpr uint8_t CANOPY_PARAMS_STAGE = 1;

/// Where the height grid's camera stands over @p frame's box, and the depths it takes in.
struct grid_view
{
    math::vec3 eye{0.0f};
    float near_clip = 0.0f;
    float far_clip = 0.0f;
};

auto get_grid_view(const terrain_sun_shadow_frame& frame) -> grid_view
{
    const math::vec3 centre = frame.bounds.get_center();
    grid_view view;
    view.eye = math::vec3(centre.x, frame.bounds.max.y + GRID_DEPTH_MARGIN, centre.z);
    view.near_clip = 0.5f * GRID_DEPTH_MARGIN;
    view.far_clip = frame.bounds.max.y - frame.bounds.min.y + 2.0f * GRID_DEPTH_MARGIN;
    return view;
}

/// The coarsest level of detail whose samples lie no farther apart than @p texel metres, for samples @p spacing apart
/// at level 0: the grid then reads the surface at every texel, with the fewest triangles that do.
auto get_grid_level(float spacing, float texel) -> uint32_t
{
    uint32_t level = 0;
    while(level < 16 && spacing * float(2u << level) <= texel)
    {
        ++level;
    }
    return level;
}

/// Gathers @p registry's active terrains that cast shadows and have their data, on every layer: how the grid draws
/// each, and what its key reads. Whether one still waits for the data its bake key names.
auto gather_casters(entt::registry& registry, std::vector<terrain_draw>& draws, std::vector<terrain_sun_shadow_caster>& casters)
    -> bool
{
    bool is_waiting = false;
    registry.view<terrain_component, active_component>().each(
        [&](auto /*entity*/, auto&& terrain, auto&& /*active*/)
        {
            const auto& data = terrain.get_data();
            if(!terrain.casts_shadows)
            {
                return;
            }
            if(!data)
            {
                is_waiting = is_waiting || terrain.get_bake_key() != 0;
                return;
            }
            if(data->tiles.empty())
            {
                return;
            }
            terrain_draw draw;
            draw.data = data;
            draw.origin = terrain.get_origin();
            draw.settings = terrain.get_draw_settings();
            casters.push_back({data->key, draw.origin, terrain.get_world_bounds()});
            draws.push_back(std::move(draw));
        });
    return is_waiting;
}

/// A render target of @p size and @p format, clamped at its edges.
auto make_sun_shadow_target(const math::uvec2& size, bgfx::TextureFormat::Enum format, uint64_t flags) -> gfx::texture::ptr
{
    auto texture =
        std::make_shared<gfx::texture>(uint16_t(size.x), uint16_t(size.y), false, 1, format, BGFX_TEXTURE_RT | BGFX_SAMPLER_UVW_CLAMP | flags);
    return texture->is_valid() ? texture : nullptr;
}

/// The bytes of a texel of each target: the grid's D16, the map's RG16F.
constexpr size_t GRID_TEXEL_BYTES = 2;
constexpr size_t MAP_TEXEL_BYTES = 4;

/// A number no map published before has had (terrain_sun_shadow::map::serial).
auto get_next_map_serial() -> uint64_t
{
    static std::atomic<uint64_t> serial{0};
    return ++serial;
}

/// Whether @p casters' box has ground to cover (x and z) and heights in order, and @p resolution texels to cover it.
auto has_extent(const math::bbox& casters, uint32_t resolution) -> bool
{
    const bool has_ground = casters.max.x > casters.min.x && casters.max.z > casters.min.z;
    return resolution > 0 && has_ground && casters.max.y >= casters.min.y;
}

/// The step between half floats at @p value's size: the most rounding to the nearest, or toward zero, moves it by.
auto get_half_float_step(float value) -> float
{
    return std::ldexp(1.0f, std::max(std::ilogb(std::max(std::abs(value), 1.0e-4f)), -14) - 10);
}

/// Whether @p canopy holds maps the height grid can draw from.
auto has_canopy_maps(const terrain_sun_shadow_canopy* canopy) -> bool
{
    return canopy != nullptr && canopy->color && canopy->params && canopy->size > 0.0f && canopy->texels > 0;
}

/// Whether @p canopy's crowns can stand on @p patch of @p draw.
auto can_canopy_stand_on(const terrain_sun_shadow_canopy& canopy, const terrain_draw& draw, const terrain_patch& patch) -> bool
{
    return !canopy.covers || canopy.covers(terrain_renderer::get_patch_bounds(draw, patch));
}

/// The patches @p draws selected, and of them those @p canopy (null for none) can stand on: the instances the height
/// grid takes.
auto get_grid_patch_count(const std::vector<terrain_draw>& draws, const terrain_sun_shadow_canopy* canopy) -> uint32_t
{
    uint32_t patches = 0;
    for(const auto& draw : draws)
    {
        patches += uint32_t(draw.patches.size());
        if(canopy != nullptr)
        {
            patches += uint32_t(std::count_if(draw.patches.begin(),
                                              draw.patches.end(),
                                              [&](const terrain_patch& patch)
                                              {
                                                  return can_canopy_stand_on(*canopy, draw, patch);
                                              }));
        }
    }
    return patches;
}

/// The world box of @p casters.
auto get_caster_box(const std::vector<terrain_sun_shadow_caster>& casters) -> math::bbox
{
    math::bbox box;
    for(const auto& caster : casters)
    {
        box.add_point(caster.bounds.min);
        box.add_point(caster.bounds.max);
    }
    return box;
}

/// The sweep's passes over rows of @p reach steps after their first texel. After the first pass a texel holds the
/// ground one stride ahead, after p more the ground of the RADIX^p steps from there: enough passes that it reads every
/// step to the far end of its row.
auto get_sun_shadow_pass_count(uint32_t reach) -> uint32_t
{
    uint32_t passes = 0;
    uint32_t covered = 1;
    while(TERRAIN_SUN_SHADOW_START + float(covered - 1u) < float(reach))
    {
        covered *= TERRAIN_SUN_SHADOW_RADIX;
        ++passes;
    }
    return 1u + passes;
}

/// The resolution @p frame was made at: the texels of its grid's longer side.
auto get_grid_resolution(const terrain_sun_shadow_frame& frame) -> uint32_t
{
    return std::max(frame.grid_size.x, frame.grid_size.y);
}

/// Whether a budget of @p budget passes a frame (0 for all) runs @p passes in one frame.
auto runs_in_one_frame(uint32_t budget, uint32_t passes) -> bool
{
    return budget == 0 || budget >= passes;
}

/// @p wanted as the device can hold it: a map is as tall as its grid's two sides together
/// (terrain_sun_shadow_frame::size), so the grid's longer side is at most half the largest texture.
auto get_device_resolution(uint32_t wanted) -> uint32_t
{
    const uint32_t largest = gfx::get_device_caps().max_texture_size;
    return largest > 0 ? std::min(wanted, largest / 2u) : wanted;
}
} // namespace

auto round_terrain_sun_direction(const math::vec3& toward_sun) -> math::vec3
{
    const float length = math::length(toward_sun);
    const math::vec3 unit = length > 0.0f ? toward_sun / length : math::vec3(0.0f, 1.0f, 0.0f);
    const math::vec3 rounded = math::round(unit / TERRAIN_SUN_SHADOW_SUN_STEP) * TERRAIN_SUN_SHADOW_SUN_STEP;
    const float across = std::sqrt(rounded.x * rounded.x + rounded.z * rounded.z);
    // Straight up has no direction across the ground: any does, the sun then shadows nothing.
    const math::vec2 heading = across > 0.0f ? math::vec2(rounded.x, rounded.z) / across : math::vec2(1.0f, 0.0f);
    const float elevation =
        std::clamp(std::atan2(rounded.y, across), TERRAIN_SUN_SHADOW_MIN_ELEVATION, TERRAIN_SUN_SHADOW_MAX_ELEVATION);
    const float cos_elevation = std::cos(elevation);
    return {heading.x * cos_elevation, std::sin(elevation), heading.y * cos_elevation};
}

auto make_terrain_sun_shadow_camera(const terrain_sun_shadow_frame& frame) -> camera
{
    const grid_view view = get_grid_view(frame);
    camera result;
    result.set_projection_mode(projection_mode::orthographic);
    result.set_viewport_size({frame.grid_size.x, frame.grid_size.y});
    result.set_orthographic_size(0.5f * float(frame.grid_size.y) * frame.texel);
    result.set_near_clip(view.near_clip);
    result.set_far_clip(view.far_clip);
    // Looking down with +z up the image: x runs along the map's u, and row 0 is at the box's +z edge.
    result.look_at(view.eye, view.eye - math::vec3(0.0f, 1.0f, 0.0f), math::vec3(0.0f, 0.0f, 1.0f));
    return result;
}

auto make_terrain_sun_shadow_frame(const math::bbox& casters, const math::vec3& toward_sun, uint32_t resolution)
    -> hpp::optional<terrain_sun_shadow_frame>
{
    if(!has_extent(casters, resolution))
    {
        return {};
    }
    const math::vec2 extent(casters.max.x - casters.min.x, casters.max.z - casters.min.z);
    terrain_sun_shadow_frame frame;
    frame.texel = std::max(extent.x, extent.y) / float(resolution);
    frame.grid_size = math::uvec2(std::clamp(uint32_t(std::ceil(extent.x / frame.texel)), 1u, resolution),
                                  std::clamp(uint32_t(std::ceil(extent.y / frame.texel)), 1u, resolution));
    // Centred on the casters, grown to whole texels.
    const math::vec3 centre = casters.get_center();
    const math::vec2 half = 0.5f * math::vec2(frame.grid_size) * frame.texel;
    frame.bounds = math::bbox(centre.x - half.x, casters.min.y, centre.z - half.y, centre.x + half.x, casters.max.y, centre.z + half.y);
    frame.base = 0.5f * (casters.min.y + casters.max.y);
    frame.sun = round_terrain_sun_direction(toward_sun);

    // The grid's rows from the camera that draws it: clip x and y of a point, to texture coordinates with the origin
    // top-left as every backend renders. Measured about the centre, where the numbers are small.
    const camera grid_camera = make_terrain_sun_shadow_camera(frame);
    const glm::dmat4 view_proj(grid_camera.get_view_projection().get_matrix());
    const auto clip_xy = [&](double x, double z)
    {
        const glm::dvec4 clip = view_proj * glm::dvec4(x, double(centre.y), z, 1.0);
        return glm::dvec2(clip.x, clip.y);
    };
    const glm::dvec2 at = clip_xy(centre.x, centre.z);
    const glm::dvec2 along_x = clip_xy(double(centre.x) + 1.0, centre.z) - at;
    const glm::dvec2 along_z = clip_xy(centre.x, double(centre.z) + 1.0) - at;
    // An affine form of world x and z: dot(xy, (x, z)) + z.
    const glm::dvec3 grid_u(along_x.x * 0.5, along_z.x * 0.5, at.x * 0.5 + 0.5 - (along_x.x * centre.x + along_z.x * centre.z) * 0.5);
    const glm::dvec3 grid_v(-along_x.y * 0.5, -along_z.y * 0.5, 0.5 - at.y * 0.5 + (along_x.y * centre.x + along_z.y * centre.z) * 0.5);
    frame.grid_rows = {math::vec3(grid_u), math::vec3(grid_v)};

    const grid_view view = get_grid_view(frame);
    frame.grid_depth = math::vec2(view.far_clip - view.near_clip, view.eye.y - view.far_clip - frame.base);

    // The sun's direction across the ground in grid texels per metre; a step is one texel along its major axis.
    const glm::dvec3 texels_x = grid_u * double(frame.grid_size.x);
    const glm::dvec3 texels_z = grid_v * double(frame.grid_size.y);
    const double across = std::sqrt(double(frame.sun.x) * frame.sun.x + double(frame.sun.z) * frame.sun.z);
    const glm::dvec2 heading = glm::dvec2(frame.sun.x, frame.sun.z) / across;
    const glm::dvec2 per_metre(texels_x.x * heading.x + texels_x.y * heading.y, texels_z.x * heading.x + texels_z.y * heading.y);
    frame.is_major_x = std::abs(per_metre.x) >= std::abs(per_metre.y);
    const double major = frame.is_major_x ? per_metre.x : per_metre.y;
    const double minor = frame.is_major_x ? per_metre.y : per_metre.x;
    frame.direction = major > 0.0 ? 1.0f : -1.0f;
    const double shear = minor / major;
    frame.shear = float(shear);
    frame.step_length = float(1.0 / std::abs(major));
    const double tan_elevation = double(frame.sun.y) / across;
    frame.step_drop = float(double(frame.step_length) * tan_elevation);
    frame.edge_per_distance = float(2.0 * std::tan(double(TERRAIN_SUN_SHADOW_SUN_RADIUS)) * (1.0 + tan_elevation * tan_elevation));

    // The map: x along the major axis, y the minor less the shear, from row_offset up so every grid texel has a row.
    const double major_texels = frame.is_major_x ? frame.grid_size.x : frame.grid_size.y;
    const double minor_texels = frame.is_major_x ? frame.grid_size.y : frame.grid_size.x;
    frame.row_offset = float(std::max(shear, 0.0) * major_texels);
    frame.swept = math::uvec2(uint32_t(major_texels), uint32_t(std::ceil(minor_texels + std::abs(shear) * major_texels)));
    frame.size = math::uvec2(std::max(frame.grid_size.x, frame.grid_size.y), frame.grid_size.x + frame.grid_size.y);
    const glm::dvec3& major_form = frame.is_major_x ? texels_x : texels_z;
    const glm::dvec3& minor_form = frame.is_major_x ? texels_z : texels_x;
    const glm::dvec3 map_x = major_form / double(frame.size.x);
    const glm::dvec3 map_y = (minor_form - shear * major_form + glm::dvec3(0.0, 0.0, frame.row_offset)) / double(frame.size.y);
    frame.rows = {math::vec3(map_x), math::vec3(map_y)};

    frame.pass_count = get_sun_shadow_pass_count(frame.swept.x - 1u);
    frame.most_pass_count = get_sun_shadow_pass_count(get_grid_resolution(frame) - 1u);
    return frame;
}

auto get_terrain_sun_shadow_pass(const terrain_sun_shadow_frame& frame, uint32_t index) -> terrain_sun_shadow_pass
{
    terrain_sun_shadow_pass pass;
    // Whole strides, as the shader steps them.
    uint32_t stride = 1;
    for(uint32_t pass_index = 1; pass_index < index; ++pass_index)
    {
        stride *= TERRAIN_SUN_SHADOW_RADIX;
    }
    pass.steps = index == 0 ? TERRAIN_SUN_SHADOW_START : float(stride);
    pass.drop = pass.steps * frame.step_drop;
    pass.distance = pass.steps * frame.step_length;
    return pass;
}

auto make_terrain_sun_shadow_grid_key(std::vector<terrain_sun_shadow_caster> casters, uint32_t resolution, uint64_t canopy_key)
    -> uint64_t
{
    const auto order = [](const terrain_sun_shadow_caster& caster)
    {
        return std::make_tuple(caster.data_key, caster.origin.x, caster.origin.y, caster.origin.z);
    };
    std::sort(casters.begin(),
              casters.end(),
              [&](const terrain_sun_shadow_caster& a, const terrain_sun_shadow_caster& b)
              {
                  return order(a) < order(b);
              });
    uint64_t key = XXH3_64bits(&resolution, sizeof(resolution));
    for(const auto& caster : casters)
    {
        const float origin[3] = {caster.origin.x, caster.origin.y, caster.origin.z};
        key = XXH3_64bits_withSeed(&caster.data_key, sizeof(caster.data_key), key);
        key = XXH3_64bits_withSeed(origin, sizeof(origin), key);
    }
    return XXH3_64bits_withSeed(&canopy_key, sizeof(canopy_key), key);
}

auto make_terrain_sun_shadow_key(uint64_t grid_key, const math::vec3& sun) -> uint64_t
{
    const float values[3] = {sun.x, sun.y, sun.z};
    return XXH3_64bits_withSeed(values, sizeof(values), grid_key);
}

auto get_terrain_sun_shadow_reader_params(const terrain_sun_shadow_frame& frame) -> std::array<math::vec4, 3>
{
    // Between the texels the grid samples the ground can dip below the surface they make: a quarter texel of height
    // and a soft edge of half a texel at least keep it lit.
    const float least_edge = 0.5f * frame.texel;
    // And a half float's step at the heights over the casters, which a stored height may be off by, and a step of the
    // grid's depth. One step: the nearest ground sets the height of flat ground and of slopes the sun lights, and a
    // pass that keeps a texel's own height writes back the half float it read, so only the first pass rounds it.
    const float half_range = 0.5f * (frame.bounds.max.y - frame.bounds.min.y);
    const float bias = 0.25f * frame.texel + get_half_float_step(half_range) + frame.grid_depth.x / 65535.0f;
    // Up to the last texel a pass wrote along and across: past it a filtered read would reach texels no pass wrote.
    const math::vec2 written = math::vec2(frame.swept) / math::vec2(frame.size);
    return {math::vec4(frame.rows[0], written.x),
            math::vec4(frame.rows[1], written.y),
            math::vec4(frame.base, frame.edge_per_distance, least_edge, bias)};
}

terrain_sun_shadow::terrain_sun_shadow() = default;

terrain_sun_shadow::~terrain_sun_shadow() = default;

auto terrain_sun_shadow::get_map() const -> const map*
{
    return map_ ? &*map_ : nullptr;
}

auto terrain_sun_shadow::get_status() const -> status
{
    return map_ ? status::built : status_;
}

auto terrain_sun_shadow::get_texture_bytes() const -> size_t
{
    size_t bytes = 0;
    if(grid_)
    {
        bytes += size_t(grid_->info.width) * grid_->info.height * GRID_TEXEL_BYTES;
    }
    for(const auto& target : targets_)
    {
        bytes += size_t(target->info.width) * target->info.height * MAP_TEXEL_BYTES;
    }
    // A published map from targets made over since.
    const bool is_own = map_ && std::find(targets_.begin(), targets_.end(), map_->texture) == targets_.end();
    if(is_own)
    {
        bytes += size_t(map_->texture->info.width) * map_->texture->info.height * MAP_TEXEL_BYTES;
    }
    return bytes;
}

void terrain_sun_shadow::release()
{
    build_.reset();
    map_.reset();
    target_buffers_.clear();
    targets_.clear();
    grid_buffer_.reset();
    grid_.reset();
    has_grid_ = false;
    has_drawn_grid_ = false;
    lacks_canopy_ = false;
    has_missed_canopy_ = false;
    canopy_misses_ = 0;
    grid_key_ = 0;
    start_program_.reset();
    sweep_program_.reset();
    grid_fragment_ = {};
}

auto terrain_sun_shadow::get_program_revision() const -> uint64_t
{
    if(!start_program_ || !sweep_program_)
    {
        return 0;
    }
    return (uint64_t(start_program_->get_revision()) << 32u) | sweep_program_->get_revision();
}

auto terrain_sun_shadow::prepare_programs() -> bool
{
    if(!sweep_program_)
    {
        if(!u_build_)
        {
            // Uniforms before programs (the OpenGL order contract).
            uniforms_cache cache;
            cache.cache_uniform(nullptr, u_build_, "u_terrain_sun_shadow_build", bgfx::UniformType::Vec4, 3);
            cache.cache_uniform(nullptr, s_source_, "s_terrain_sun_shadow_source", bgfx::UniformType::Sampler);
            cache.cache_uniform(nullptr, s_canopy_color_, "s_far_canopy_color", bgfx::UniformType::Sampler);
            cache.cache_uniform(nullptr, s_canopy_params_, "s_far_canopy_params", bgfx::UniformType::Sampler);
            cache.cache_uniform(nullptr, u_canopy_map_, "u_far_canopy_map", bgfx::UniformType::Vec4);
            cache.cache_uniform(nullptr, u_canopy_view_, "u_far_canopy_view", bgfx::UniformType::Vec4);
        }
        auto& am = engine::context().get_cached<asset_manager>();
        const auto vertex = am.get_asset<gfx::shader>("engine:/data/shaders/vs_clip_quad.eshader");
        const auto fragment = am.get_asset<gfx::shader>("engine:/data/shaders/terrain/fs_terrain_sun_shadow.eshader");
        start_program_ = std::make_unique<gpu_program>(vertex, gfx::shader::DEFAULT_VARIANT, fragment, "first");
        sweep_program_ = std::make_unique<gpu_program>(vertex, gfx::shader::DEFAULT_VARIANT, fragment, gfx::shader::DEFAULT_VARIANT);
        grid_fragment_ = am.get_asset<gfx::shader>("engine:/data/shaders/shadowmaps/fs_shadowmaps_color_black.eshader");
    }
    // Both asked, so both build in the frame their shaders arrive.
    const bool is_start_ready = start_program_->begin();
    const bool is_sweep_ready = sweep_program_->begin();
    start_program_->end();
    sweep_program_->end();
    return is_start_ready && is_sweep_ready;
}

auto terrain_sun_shadow::prepare_targets(const terrain_sun_shadow_frame& frame, size_t count) -> bool
{
    const bool is_same_size = grid_ && grid_->info.width == frame.grid_size.x && grid_->info.height == frame.grid_size.y;
    if(!is_same_size)
    {
        // The published map keeps its own texture until a new one replaces it.
        target_buffers_.clear();
        targets_.clear();
        grid_buffer_.reset();
        has_grid_ = false;
        grid_ = make_sun_shadow_target(frame.grid_size, bgfx::TextureFormat::D16, BGFX_SAMPLER_POINT);
        if(grid_)
        {
            grid_buffer_ = std::make_shared<gfx::frame_buffer>(std::vector<gfx::texture::ptr>{grid_});
        }
    }
    while(grid_ && targets_.size() < count)
    {
        auto target = make_sun_shadow_target(frame.size, bgfx::TextureFormat::RG16F, 0);
        if(!target)
        {
            break;
        }
        target_buffers_.push_back(std::make_shared<gfx::frame_buffer>(std::vector<gfx::texture::ptr>{target}));
        targets_.push_back(std::move(target));
    }
    return grid_ && targets_.size() >= count;
}

auto terrain_sun_shadow::is_known_failure(const failed_targets& failed, const math::uvec2& size) const -> bool
{
    return failed.size && *failed.size == size && updated_frame_ - failed.frame < TERRAIN_SUN_SHADOW_RETRY_FRAMES;
}

auto terrain_sun_shadow::make_work_targets(const terrain_sun_shadow_frame& frame) -> bool
{
    if(!is_known_failure(failed_work_, frame.size) && prepare_targets(frame, 2))
    {
        failed_work_ = {};
        return true;
    }
    if(!failed_work_.size || *failed_work_.size != frame.size)
    {
        APPLOG_WARNING("The device could not make the textures of the terrains' sun shadow map at {} by {} texels, so it "
                       "is not built.",
                       frame.size.x,
                       frame.size.y);
    }
    if(!is_known_failure(failed_work_, frame.size))
    {
        failed_work_ = {frame.size, updated_frame_};
    }
    return false;
}

auto terrain_sun_shadow::make_spare_target(const terrain_sun_shadow_frame& frame) -> bool
{
    if(is_known_failure(failed_spare_, frame.size))
    {
        return false;
    }
    if(prepare_targets(frame, 3))
    {
        return true;
    }
    failed_spare_ = {frame.size, updated_frame_};
    return false;
}

void terrain_sun_shadow::release_spare_target()
{
    for(size_t index = targets_.size(); index-- > 0 && targets_.size() > 2;)
    {
        if(!map_ || targets_[index] != map_->texture)
        {
            targets_.erase(targets_.begin() + std::ptrdiff_t(index));
            target_buffers_.erase(target_buffers_.begin() + std::ptrdiff_t(index));
        }
    }
}

auto terrain_sun_shadow::start_build(uint64_t key, uint64_t grid_key, const terrain_sun_shadow_frame& frame, bool finishes_now)
    -> bool
{
    // The targets of the frame's size first: a new size leaves the published map's texture out of them.
    if(!make_work_targets(frame))
    {
        release();
        status_ = status::no_textures;
        return false;
    }
    // A build over several frames writes neither target the published map reads; one that finishes before any
    // reader of this frame may. Without room for a third target, the published map goes before a build over several
    // frames.
    const bool is_map_a_target = map_ && std::find(targets_.begin(), targets_.end(), map_->texture) != targets_.end();
    bool keeps_map = !finishes_now && is_map_a_target;
    if(keeps_map && !make_spare_target(frame))
    {
        map_.reset();
        keeps_map = false;
    }
    build next;
    next.key = key;
    next.grid_key = grid_key;
    next.frame = frame;
    size_t found = 0;
    for(size_t index = 0; index < targets_.size() && found < 2; ++index)
    {
        if(!keeps_map || targets_[index] != map_->texture)
        {
            next.slots[found++] = index;
        }
    }
    build_ = next;
    return true;
}

auto terrain_sun_shadow::draw_grid(const std::vector<terrain_draw>& draws,
                                   terrain_renderer& renderer,
                                   const terrain_sun_shadow_canopy* canopy) -> bool
{
    const terrain_sun_shadow_frame& frame = build_->frame;
    std::vector<terrain_draw> grid_draws = draws;
    for(auto& draw : grid_draws)
    {
        draw.settings.patch_quads = GRID_PATCH_QUADS;
        renderer.select_level(draw, get_grid_level(draw.data->layout.sample_spacing, frame.texel));
    }
    // All of them or none: a grid missing some would be kept as whole. A frame without room tries again later. The
    // grid draws at the start of its view's camera frame, ahead of that view's instanced draws (views rendered before
    // it in the frame have taken theirs), and takes about (grid texels / GRID_PATCH_QUADS)^2 instances of a terrain,
    // and one more for each patch a far canopy stands on. A far canopy without room of its own is left out of this
    // grid, so the terrains still cast, and tried again at the grid's pace a few times (lacks_canopy_).
    if(!terrain_renderer::has_instance_room(get_grid_patch_count(grid_draws, nullptr)))
    {
        static bool is_reported = false;
        if(!is_reported)
        {
            is_reported = true;
            APPLOG_WARNING("The terrains' sun shadow grid found no room in the frame's instance buffers, so it waits for a "
                           "frame that has some.");
        }
        return false;
    }
    const bool draws_canopy = canopy != nullptr && terrain_renderer::has_instance_room(get_grid_patch_count(grid_draws, canopy));
    has_missed_canopy_ = canopy != nullptr && !draws_canopy;
    if(has_missed_canopy_)
    {
        static bool is_canopy_reported = false;
        if(!is_canopy_reported)
        {
            is_canopy_reported = true;
            APPLOG_WARNING("The far canopy found no room in the frame's instance buffers beside the terrains' sun shadow "
                           "grid, so the terrains cast without it. It is tried again a few times, then when it changes.");
        }
    }
    const camera grid_camera = make_terrain_sun_shadow_camera(frame);
    gfx::render_pass pass("Terrain/Sun Shadow Grid");
    pass.bind(grid_buffer_.get());
    pass.clear(BGFX_CLEAR_DEPTH, 0, gfx::camera_far_depth, 0);
    grid_camera.set_pass_view_proj(pass, grid_camera.get_projection());
    // The highest surface wins, from either side: the view looks down on every patch.
    const uint64_t state = BGFX_STATE_WRITE_Z | gfx::depth_test_nearer;
    // Terrains that draw nothing (all holes, or heights the GPU could not hold) leave the grid empty there.
    bool is_complete = true;
    for(const auto& draw : grid_draws)
    {
        bool is_draw_complete = true;
        renderer.submit_position_only(pass.id, draw, grid_fragment_, gfx::shader::DEFAULT_VARIANT, state, [] {}, &is_draw_complete);
        is_complete = is_complete && is_draw_complete;
    }
    if(draws_canopy)
    {
        is_complete = draw_grid_canopy(pass.id, grid_draws, renderer, *canopy, state) && is_complete;
    }
    return is_complete;
}

void terrain_sun_shadow::count_canopy_miss(const terrain_sun_shadow_canopy* missed)
{
    if(missed == nullptr)
    {
        canopy_misses_ = 0;
        return;
    }
    canopy_misses_ = missed->key == missed_canopy_key_ ? canopy_misses_ + 1u : 1u;
    missed_canopy_key_ = missed->key;
}

auto terrain_sun_shadow::draw_grid_canopy(bgfx::ViewId view,
                                          const std::vector<terrain_draw>& draws,
                                          terrain_renderer& renderer,
                                          const terrain_sun_shadow_canopy& canopy,
                                          uint64_t state) -> bool
{
    const auto set_values = [&]()
    {
        gfx::set_texture(s_canopy_color_, CANOPY_COLOR_STAGE, canopy.color);
        gfx::set_texture(s_canopy_params_, CANOPY_PARAMS_STAGE, canopy.params);
        gfx::set_uniform(u_canopy_map_, math::vec4(canopy.corner, 1.0f / canopy.size, float(canopy.texels)));
        gfx::set_uniform(u_canopy_view_, math::vec4(get_terrain_sun_shadow_canopy_eye(canopy.corner), 1.0f));
    };
    bool is_complete = true;
    for(const auto& draw : draws)
    {
        const auto has_crowns = [&](const terrain_patch& patch)
        {
            return can_canopy_stand_on(canopy, draw, patch);
        };
        bool is_draw_complete = true;
        renderer.submit_far_canopy_position(view, draw, grid_fragment_, state, set_values, has_crowns, &is_draw_complete);
        is_complete = is_complete && is_draw_complete;
    }
    return is_complete;
}

auto terrain_sun_shadow::prepare_grid(const std::vector<terrain_draw>& draws,
                                      terrain_renderer& renderer,
                                      const terrain_sun_shadow_canopy* canopy) -> bool
{
    if(has_grid_ && grid_key_ == build_->grid_key)
    {
        return true;
    }
    // The pass clears the grid: until a draw of every patch fills it, it holds no terrains. The grid's pace counts
    // from the grids drawn whole.
    has_grid_ = draw_grid(draws, renderer, canopy);
    // A kept grid that left its canopy out holds no key, so the next build draws it again: a few in a row, then the
    // canopy waits for a change of its own.
    if(has_grid_)
    {
        count_canopy_miss(has_missed_canopy_ ? canopy : nullptr);
        lacks_canopy_ = canopy_misses_ > 0u && canopy_misses_ < TERRAIN_SUN_SHADOW_CANOPY_TRIES;
    }
    grid_key_ = lacks_canopy_ ? 0 : build_->grid_key;
    if(has_grid_)
    {
        grid_frame_ = updated_frame_;
        has_drawn_grid_ = true;
    }
    return has_grid_;
}

void terrain_sun_shadow::run_pass()
{
    build& current = *build_;
    const terrain_sun_shadow_frame& frame = current.frame;
    const uint32_t index = current.next_pass;
    const terrain_sun_shadow_pass pass = get_terrain_sun_shadow_pass(frame, index);
    const size_t written = current.slots[index % 2];
    const size_t read = current.slots[(index + 1) % 2];
    gpu_program& program = index == 0 ? *start_program_ : *sweep_program_;
    if(index == 0)
    {
        current.revision = get_program_revision();
    }

    gfx::render_pass view(index == 0 ? "Terrain/Sun Shadow Start" : "Terrain/Sun Shadow Sweep");
    view.bind(target_buffers_[written].get());
    // The rows this sun fills, and one more along and across them: a filtered read at the map's edge reaches it.
    bgfx::setViewRect(view.id,
                      0,
                      0,
                      uint16_t(std::min(frame.swept.x + 1u, frame.size.x)),
                      uint16_t(std::min(frame.swept.y + 1u, frame.size.y)));
    program.begin();
    const math::vec4 values[3] = {math::vec4(frame.direction, pass.steps, pass.drop, pass.distance),
                                  math::vec4(frame.shear, frame.row_offset, float(frame.swept.x), frame.is_major_x ? 1.0f : 0.0f),
                                  math::vec4(float(frame.grid_size.x), float(frame.grid_size.y), frame.grid_depth)};
    u_build_->set_uniform(values, 3);
    gfx::set_texture(s_source_, SOURCE_STAGE, index == 0 ? grid_ : targets_[read]);
    bgfx::setState(gfx::clip_quad(1.0f) | BGFX_STATE_WRITE_RGB);
    bgfx::submit(view.id, program.native_handle());
    program.end();
    ++current.next_pass;
}

void terrain_sun_shadow::publish_finished_build()
{
    if(build_->next_pass < build_->frame.pass_count)
    {
        return;
    }
    // The last pass wrote the slot of its index.
    const size_t last = build_->slots[(build_->frame.pass_count - 1u) % 2];
    map_ = map{targets_[last], build_->frame, get_next_map_serial()};
    // One over a grid that left its canopy out is built again.
    map_key_ = lacks_canopy_ ? 0 : build_->key;
    // Programs built again while it ran build it again.
    map_revision_ = build_->revision;
    build_.reset();
}

auto terrain_sun_shadow::begin_frame() -> bool
{
    const uint32_t frame_number = gfx::get_render_frame();
    if(has_updated_ && updated_frame_ == frame_number)
    {
        return false;
    }
    has_updated_ = true;
    updated_frame_ = frame_number;
    used_frame_ = frame_number;
    return true;
}

auto terrain_sun_shadow::is_map_over(const terrain_sun_shadow_frame& frame) const -> bool
{
    if(!map_)
    {
        return false;
    }
    const math::bbox& shown = map_->frame.bounds;
    return map_->frame.grid_size == frame.grid_size && shown.min.x == frame.bounds.min.x && shown.min.z == frame.bounds.min.z &&
           shown.max.x == frame.bounds.max.x && shown.max.z == frame.bounds.max.z;
}

auto terrain_sun_shadow::is_map_current(uint64_t key) -> bool
{
    if(!map_ || map_key_ != key)
    {
        return false;
    }
    // Programs built again (their shaders reloaded, which update's prepare_programs picks up) build the map again.
    return get_program_revision() == map_revision_;
}

auto terrain_sun_shadow::waits_for_grid_pace(uint64_t grid_key) const -> bool
{
    const bool changes_grid = !has_grid_ || grid_key_ != grid_key;
    return changes_grid && has_drawn_grid_ && updated_frame_ - grid_frame_ < TERRAIN_SUN_SHADOW_GRID_FRAMES;
}

auto terrain_sun_shadow::is_build_replanned(const terrain_sun_shadow_frame& frame) const -> bool
{
    return build_ && (build_->next_pass == 0 || get_grid_resolution(build_->frame) != get_grid_resolution(frame));
}

auto terrain_sun_shadow::plan_build(uint64_t key, uint64_t grid_key, const terrain_sun_shadow_frame& frame, uint32_t budget) -> bool
{
    // A build planned to finish in one frame may write the published map's texture, and does finish in the frame its
    // first pass runs. One under way finishes first, so a sun that keeps turning and terrains that keep moving still
    // get maps.
    if(is_build_replanned(frame))
    {
        build_.reset();
    }
    if(build_)
    {
        return true;
    }
    // A budget that builds the map of any sun over this grid in one frame needs no spare target.
    if(runs_in_one_frame(budget, frame.most_pass_count))
    {
        release_spare_target();
    }
    if(is_map_current(key))
    {
        return false;
    }
    // Terrains that keep changing (sculpting, a drag) get a new map at the grid's pace, the last one showing meanwhile.
    if(waits_for_grid_pace(grid_key))
    {
        return false;
    }
    // Past the pace, a map over other ground (terrains moved, added or let go, another scene) goes while the new one
    // builds.
    if(map_ && !is_map_over(frame))
    {
        map_.reset();
    }
    return start_build(key, grid_key, frame, runs_in_one_frame(budget, frame.pass_count));
}

void terrain_sun_shadow::update(entt::registry& registry,
                                terrain_renderer& renderer,
                                const math::vec3& toward_sun,
                                const settings& config,
                                const terrain_sun_shadow_canopy* canopy)
{
    if(!begin_frame())
    {
        return;
    }
    if(config.resolution == 0)
    {
        release();
        status_ = status::off;
        return;
    }
    status_ = status::building;
    std::vector<terrain_draw> draws;
    std::vector<terrain_sun_shadow_caster> casters;
    const bool is_waiting = gather_casters(registry, draws, casters);
    const uint32_t resolution = get_device_resolution(config.resolution);
    // A map waits for every terrain that casts into it, the last one and its textures kept meanwhile: a terrain
    // reloads its data whenever it bakes again. One whose data does not come in a while is left out.
    if(!is_waiting)
    {
        waiting_since_.reset();
    }
    else if(!waiting_since_)
    {
        waiting_since_ = updated_frame_;
    }
    if(is_waiting && updated_frame_ - *waiting_since_ < TERRAIN_SUN_SHADOW_LOAD_FRAMES)
    {
        return;
    }
    if(casters.empty())
    {
        release();
        status_ = status::no_casters;
        return;
    }
    // The programs first: a far canopy casts once its program can draw, so one still loading, or one a device cannot
    // make, leaves the terrains' map to build without it.
    if(!prepare_programs())
    {
        return;
    }
    const terrain_sun_shadow_canopy* cast_canopy =
        has_canopy_maps(canopy) && renderer.prepare_far_canopy_position(grid_fragment_) ? canopy : nullptr;
    math::bbox box = get_caster_box(casters);
    if(cast_canopy != nullptr)
    {
        box.max.y += TERRAIN_SUN_SHADOW_CANOPY_HEADROOM;
    }
    const auto frame = make_terrain_sun_shadow_frame(box, toward_sun, resolution);
    if(!frame)
    {
        release();
        status_ = status::no_casters;
        return;
    }
    const uint64_t grid_key = make_terrain_sun_shadow_grid_key(casters, resolution, cast_canopy != nullptr ? cast_canopy->key : 0);
    const uint64_t key = make_terrain_sun_shadow_key(grid_key, frame->sun);
    if(!plan_build(key, grid_key, *frame, config.passes_per_frame))
    {
        return;
    }
    // The first pass reads the grid.
    if(build_->next_pass == 0 && !prepare_grid(draws, renderer, cast_canopy))
    {
        return;
    }
    const uint32_t remaining = build_->frame.pass_count - build_->next_pass;
    const uint32_t count = config.passes_per_frame == 0 ? remaining : std::min(remaining, config.passes_per_frame);
    for(uint32_t pass = 0; pass < count; ++pass)
    {
        run_pass();
    }
    publish_finished_build();
}

} // namespace unravel
