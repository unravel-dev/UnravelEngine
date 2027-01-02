#include "pipeline_internal.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/foliage/foliage_far_canopy.h>
#include <engine/rendering/feature_limits.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/render_feature_support.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/terrain/ecs/systems/terrain_system.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace unravel
{
namespace rendering
{

namespace
{
/// Render frames the terrain's programs live without a terrain in the scene.
constexpr uint32_t TERRAIN_PROGRAM_IDLE_FRAMES = 120;
/// Texels along each side of each half of the foliage ground map.
constexpr uint16_t FOLIAGE_GROUND_TEXELS = 512;
/// The foliage ground map's side in metres: within these, and a whole number of steps, so a map keeps its size while
/// the plants' reach barely changes.
constexpr float FOLIAGE_GROUND_MIN_SIZE = 32.0f;
constexpr float FOLIAGE_GROUND_MAX_SIZE = 1024.0f;
constexpr float FOLIAGE_GROUND_SIZE_STEP = 16.0f;
/// The map's side over the farthest a plant taking on the ground is drawn: twice it, and a fifth more, so the plants
/// stay inside the band at the map's edge where the blend fades out (foliage_ground.sh's FOLIAGE_GROUND_EDGE).
constexpr float FOLIAGE_GROUND_SIZE_PER_REACH = 2.5f;
/// Metres above the highest terrain and below the lowest that the ground map's camera takes in.
constexpr float FOLIAGE_GROUND_DEPTH_MARGIN = 10.0f;
/// How far the camera moves, in metres, before a tile whose patches morph draws its shadow again.
constexpr float TERRAIN_SHADOW_MORPH_STEP = 0.25f;

/// Whether some vertex of @p patch of @p draw is morphing: its farthest LOD distance is in its level's morph band.
auto is_patch_morphing(const terrain_draw& draw, const terrain_patch& patch) -> bool
{
    const math::bbox box = terrain_renderer::get_patch_bounds(draw, patch);
    const math::vec3& camera = draw.lod_camera;
    const float dx = std::max(std::abs(box.min.x - camera.x), std::abs(box.max.x - camera.x));
    const float dz = std::max(std::abs(box.min.z - camera.z), std::abs(box.max.z - camera.z));
    // Its vertices morph past (1 - TERRAIN_MORPH_SHARE) of its reach, which is least at a corner.
    const float least_reach = std::min({patch.reach.x, patch.reach.y, patch.reach.z, patch.reach.w});
    return std::sqrt(dx * dx + dz * dz + camera.y * camera.y) >= (1.0f - TERRAIN_MORPH_SHARE) * least_reach;
}


/// Whether @p registry has a terrain at all.
auto has_terrains(entt::registry& registry) -> bool
{
    return !registry.storage<terrain_component>().empty();
}

/// The next entry of @p draws for @p terrain, emptied; the list grows when it has none left.
auto acquire_terrain_draw(std::vector<terrain_draw>& draws, size_t& count, const terrain_component& terrain) -> terrain_draw&
{
    if(count == draws.size())
    {
        draws.emplace_back();
    }
    auto& draw = draws[count++];
    draw.data = terrain.get_data();
    draw.origin = terrain.get_origin();
    draw.settings = terrain.get_draw_settings();
    draw.surface = terrain.get_material().get();
    draw.layers.reset();
    draw.patches.clear();
    return draw;
}

/// Lets go of the data of the first @p count entries of @p draws and empties the count.
void release_terrain_draws(std::vector<terrain_draw>& draws, size_t& count)
{
    for(size_t i = 0; i < count; ++i)
    {
        draws[i].data.reset();
        draws[i].surface.reset();
        draws[i].layers.reset();
        draws[i].reach_fields.reset();
    }
    count = 0;
}

/// The side of the ground map for plants reaching @p reach metres from the camera.
auto get_foliage_ground_size(float reach) -> float
{
    const float wanted = std::ceil(FOLIAGE_GROUND_SIZE_PER_REACH * reach / FOLIAGE_GROUND_SIZE_STEP) * FOLIAGE_GROUND_SIZE_STEP;
    return std::clamp(wanted, FOLIAGE_GROUND_MIN_SIZE, FOLIAGE_GROUND_MAX_SIZE);
}

/// The map's u_foliage_ground rows for a view whose origin is @p origin: where an offset from it lands on the map that
/// @p view_proj (world to clip, looking straight down) draws, and half a texel of the map.
void set_foliage_ground_rows(foliage_ground_map& map, const math::mat4& view_proj, const math::vec3& origin)
{
    // Clip x and y of the origin and of a metre along x and z from it: the map is flat on the ground.
    const auto clip_xy = [&](const math::vec3& point)
    {
        return math::vec2(view_proj * math::vec4(point, 1.0f));
    };
    const math::vec2 at = clip_xy(origin);
    const math::vec2 along_x = clip_xy(origin + math::vec3(1.0f, 0.0f, 0.0f)) - at;
    const math::vec2 along_z = clip_xy(origin + math::vec3(0.0f, 0.0f, 1.0f)) - at;
    // Clip to texture coordinates with the origin top-left, as every backend renders.
    const float half_texel = 0.5f / float(FOLIAGE_GROUND_TEXELS);
    map.rows[0] = math::vec4(along_x.x * 0.5f, along_z.x * 0.5f, at.x * 0.5f + 0.5f, half_texel);
    map.rows[1] = math::vec4(-along_x.y * 0.5f, -along_z.y * 0.5f, 0.5f - at.y * 0.5f, half_texel);
}

/// Whether every active terrain of @p registry that casts shadows is on a layer @p render_mask draws: the map holds them
/// all, and a view that leaves one out takes its shadow from the cascades alone, which leave it out too.
auto are_casters_rendered(entt::registry& registry, const layer_mask& render_mask) -> bool
{
    bool are_rendered = true;
    registry.view<terrain_component, active_component>().each(
        [&](auto entity, auto&& terrain, auto&& /*active*/)
        {
            are_rendered = are_rendered && (!terrain.casts_shadows || pipeline::is_on_rendered_layer(registry, entity, render_mask));
        });
    return are_rendered;
}

/// The terrains' sun shadow map as the project's graphics settings build it: a resolution of 0 when they turn it off.
auto get_project_terrain_sun_shadow_settings() -> terrain_sun_shadow::settings
{
    const auto& ctx = engine::context();
    const auto terrain =
        ctx.has<settings>() ? ctx.get<settings>().graphics.terrain : settings::graphics_settings::terrain_settings{};
    terrain_sun_shadow::settings config;
    config.resolution = terrain.get_sun_shadow_resolution();
    config.passes_per_frame = terrain.get_sun_shadow_passes_per_frame();
    return config;
}

/// Whether @p cache holds a far canopy map.
auto holds_far_canopy_map(const foliage_far_canopy_cache* cache) -> bool
{
    return cache != nullptr && cache->get_map().color && cache->get_key() != 0;
}

/// The far canopy of @p cache as it casts into the terrains' sun shadow map, or none while the cache holds no map. The
/// predicate it gives reads @p cache's cover, so it lives no longer than this frame's update.
auto make_terrain_sun_shadow_canopy(const foliage_far_canopy_cache* cache) -> hpp::optional<terrain_sun_shadow_canopy>
{
    if(!holds_far_canopy_map(cache))
    {
        return hpp::nullopt;
    }
    const auto& map = cache->get_map();
    terrain_sun_shadow_canopy canopy;
    canopy.color = map.color;
    canopy.params = map.params;
    canopy.corner = map.corner;
    canopy.size = map.size;
    canopy.texels = FOLIAGE_FAR_CANOPY_SIZE;
    // Its content and where it lies: a map that moved with its camera holds other ground.
    const float square[3] = {map.corner.x, map.corner.y, map.size};
    const uint64_t content = cache->get_key();
    canopy.key = XXH3_64bits_withSeed(square, sizeof(square), content);
    const auto* cover = &cache->get_cover();
    canopy.covers = [cover, eye = get_terrain_sun_shadow_canopy_eye(map.corner)](const math::bbox& bounds)
    {
        return can_show_foliage_far_canopy(*cover, bounds, eye, 1.0f);
    };
    return canopy;
}

/// What the Terrain Sun Shadow debug view says when the scene's map is not there: why, by @p status.
auto get_terrain_sun_shadow_absence(terrain_sun_shadow::status status) -> const char*
{
    switch(status)
    {
        case terrain_sun_shadow::status::no_casters:
            return "No active terrain casts shadows.";
        case terrain_sun_shadow::status::no_textures:
            return "The device could not make the textures of the terrains' sun shadow map.";
        case terrain_sun_shadow::status::off:
            return "The project's graphics settings turn the terrains' sun shadows off.";
        default:
            return "The terrains' sun shadow map is being built.";
    }
}

/// The world box of tile @p tile of @p draw: its extent and its height range.
auto get_tile_bounds(const terrain_draw& draw, uint32_t tile) -> math::bbox
{
    const terrain_layout& layout = draw.data->layout;
    const float size = layout.get_tile_size();
    const float x0 = draw.origin.x + float(tile % layout.tiles_x) * size;
    const float z0 = draw.origin.z + float(tile / layout.tiles_x) * size;
    const auto& bounds = draw.data->tiles[tile].node_bounds;
    // The tile's node is the last of its tree.
    const size_t root = layout.get_node_count() - 1;
    const float low = draw.origin.y + layout.decode_height(bounds[root * 2]);
    const float high = draw.origin.y + layout.decode_height(bounds[root * 2 + 1]);
    return math::bbox(x0, low, z0, x0 + size, high, z0 + size);
}
} // namespace

auto deferred::terrain_shadow_caster::bind_shadow_geometry() const -> bool
{
    // The caster draws through submit_own_shadow.
    return false;
}

auto deferred::terrain_shadow_caster::get_shadow_material() const -> const material&
{
    return *shadow_material;
}

auto deferred::terrain_shadow_caster::get_shadow_key() const -> uint64_t
{
    return key;
}

auto deferred::terrain_shadow_caster::has_unbounded_shadow() const -> bool
{
    // The heights alone place its vertices.
    return false;
}

auto deferred::terrain_shadow_caster::draws_own_shadow() const -> bool
{
    return true;
}

auto deferred::terrain_shadow_caster::submit_own_shadow(const shadow_own_draw& own) const -> bool
{
    return renderer->submit_shadow(own.view, *draw, tile, terrain_shadow_pack{own.linear, own.vsm}, own.state, own.stencil) > 0;
}

void deferred::collect_terrain(const run_context& run)
{
    release_terrain_draws(terrain_draws_, terrain_draw_count_);
    auto& registry = *run.scn.registry;
    const uint32_t frame = gfx::get_render_frame();
    // The blend terrain of an earlier frame does not keep its data: its scene may be gone.
    if(terrain_blend_frame_ != frame)
    {
        terrain_blend_draw_ = {};
        terrain_blend_registry_ = nullptr;
    }
    if(!has_terrains(registry))
    {
        if(frame - terrain_seen_frame_ > TERRAIN_PROGRAM_IDLE_FRAMES)
        {
            terrain_renderer_.set_wanted(false);
        }
        return;
    }
    // Wanted while the scene has a terrain, in view or not: the GI's card captures of a terrain out of view bind its
    // layers too.
    terrain_renderer_.set_wanted(true);
    terrain_seen_frame_ = frame;
    APP_SCOPE_PERF("Rendering/Terrain/Select");
    const camera& culling_cam = run.culling.cam;
    registry.view<terrain_component, active_component>().each(
        [&](auto entity, auto&& terrain, auto&& /*active*/)
        {
            if(!terrain.get_data() || !pipeline::is_on_rendered_layer(registry, entity, run.culling.layers))
            {
                return;
            }
            if(!culling_cam.test_aabb(terrain.get_world_bounds()))
            {
                return;
            }
            auto& draw = acquire_terrain_draw(terrain_draws_, terrain_draw_count_, terrain);
            terrain_renderer_.select(draw,
                                     culling_cam.get_position(),
                                     &culling_cam.get_frustum(),
                                     terrain_renderer::get_project_error_allowance(culling_cam));
            // Only a material with Terrain Layers reads the layers: no other makes their arrays.
            const auto* graph = draw.surface ? get_terrain_graph(*draw.surface) : nullptr;
            if(graph != nullptr && graph->uses_terrain_layers())
            {
                terrain_renderer_.set_layers(draw, terrain.get_layers());
            }
        });
}

void deferred::submit_terrain(gfx::render_pass& pass, const camera& camera)
{
    if(terrain_draw_count_ == 0)
    {
        return;
    }
    geom_program& prog = geom_program_;
    const auto camera_pos = camera.get_position();
    const auto clip_planes = pipeline::get_material_clip_planes(camera);
    // No LOD transition dithers it: the morph joins the levels.
    const auto lod_params = math::vec3{0.0f, -1.0f, 1.0f};
    const auto set_geometry_uniforms = [&]()
    {
        gfx::set_uniform(prog.u_camera_wpos, camera_pos);
        gfx::set_uniform(prog.u_camera_clip_planes, clip_planes);
        gfx::set_uniform(prog.u_lod_params, lod_params);
    };
    const auto set_values = [&](const graph_material* graph)
    {
        set_geometry_uniforms();
        if(graph != nullptr)
        {
            submit_graph_material(prog, *graph, false);
        }
    };
    for(size_t index = 0; index < terrain_draw_count_; ++index)
    {
        const auto& draw = terrain_draws_[index];
        const auto* graph = draw.surface ? get_terrain_graph(*draw.surface) : nullptr;
        stats_.terrain_draws += terrain_renderer_.submit_g_buffer(pass.id, draw, graph, g_buffer_stencil_, set_values);
        stats_.drawn_terrain_patches += uint32_t(draw.patches.size());
    }
}

void deferred::render_foliage_ground(const run_context& run)
{
    foliage_ground_.is_ready = false;
    release_terrain_draws(terrain_ground_draws_, terrain_ground_draw_count_);
    auto& registry = *run.scn.registry;
    // A capture (a reflection probe's faces) draws its plants without it.
    if(!run.is_camera_run() || foliage_draw_count_ == 0 || !has_terrains(registry) || !foliage_ground_pack_program_)
    {
        return;
    }
    const float reach = get_foliage_ground_reach(run.culling.cam);
    if(!(reach > 0.0f))
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Foliage/Ground Map");
    // Centred on the camera the plants are culled for, on whole texels, so the map does not crawl under the plants as the
    // camera moves.
    const float size = get_foliage_ground_size(reach);
    const float texel = size / float(FOLIAGE_GROUND_TEXELS);
    const math::vec3 culling_eye = run.culling.cam.get_position();
    const math::vec2 centre(std::round(culling_eye.x / texel) * texel, std::round(culling_eye.z / texel) * texel);
    const math::vec2 low = centre - math::vec2(size * 0.5f);
    const math::vec2 high = centre + math::vec2(size * 0.5f);

    // The terrains under the map, and how high and low they reach.
    std::vector<entt::entity> terrains;
    float top = -std::numeric_limits<float>::max();
    float bottom = std::numeric_limits<float>::max();
    registry.view<terrain_component, active_component>().each(
        [&](auto entity, auto&& terrain, auto&& /*active*/)
        {
            if(!terrain.get_data() || !pipeline::is_on_rendered_layer(registry, entity, run.culling.layers))
            {
                return;
            }
            const math::bbox bounds = terrain.get_world_bounds();
            if(bounds.max.x < low.x || bounds.min.x > high.x || bounds.max.z < low.y || bounds.min.z > high.y)
            {
                return;
            }
            terrains.push_back(entity);
            top = std::max(top, bounds.max.y);
            bottom = std::min(bottom, bounds.min.y);
        });
    if(terrains.empty() || !make_foliage_ground_targets())
    {
        return;
    }

    // Looking straight down on the map's square from above the highest terrain, with a camera's reversed depth.
    camera ground_camera;
    ground_camera.set_projection_mode(projection_mode::orthographic);
    ground_camera.set_viewport_size({FOLIAGE_GROUND_TEXELS, FOLIAGE_GROUND_TEXELS});
    ground_camera.set_orthographic_size(size * 0.5f);
    ground_camera.set_near_clip(0.5f * FOLIAGE_GROUND_DEPTH_MARGIN);
    ground_camera.set_far_clip(top - bottom + 2.0f * FOLIAGE_GROUND_DEPTH_MARGIN);
    const math::vec3 eye(centre.x, top + FOLIAGE_GROUND_DEPTH_MARGIN, centre.y);
    ground_camera.look_at(eye, eye - math::vec3(0.0f, 1.0f, 0.0f), math::vec3(0.0f, 0.0f, 1.0f));

    for(const auto entity : terrains)
    {
        const auto& terrain = registry.get<terrain_component>(entity);
        auto& draw = acquire_terrain_draw(terrain_ground_draws_, terrain_ground_draw_count_, terrain);
        // The view's levels of detail, so the map shows the ground it draws.
        terrain_renderer_.select(draw,
                                 culling_eye,
                                 &ground_camera.get_frustum(),
                                 terrain_renderer::get_project_error_allowance(run.culling.cam));
        const auto* graph = draw.surface ? get_terrain_graph(*draw.surface) : nullptr;
        if(graph != nullptr && graph->uses_terrain_layers())
        {
            terrain_renderer_.set_layers(draw, terrain.get_layers());
        }
    }

    // The terrains into the map's G-buffer, their materials evaluated for the view's camera: a terrain that blends its
    // layers by distance shows them as the view does.
    gfx::render_pass capture_pass("Foliage/Ground Map");
    capture_pass.bind(foliage_ground_capture_.get());
    capture_pass.clear(BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x00000000, gfx::camera_far_depth, 0);
    ground_camera.set_pass_view_proj(capture_pass, ground_camera.get_projection());
    geom_program& prog = geom_program_;
    const math::vec3 camera_position = run.render_cam.get_position();
    const auto clip_planes = pipeline::get_material_clip_planes(run.render_cam);
    const auto lod_params = math::vec3{0.0f, -1.0f, 1.0f};
    const auto set_values = [&](const graph_material* graph)
    {
        gfx::set_uniform(prog.u_camera_wpos, camera_position);
        gfx::set_uniform(prog.u_camera_clip_planes, clip_planes);
        gfx::set_uniform(prog.u_lod_params, lod_params);
        if(graph != nullptr)
        {
            submit_graph_material(prog, *graph, false);
        }
    };
    uint32_t draws = 0;
    for(size_t index = 0; index < terrain_ground_draw_count_; ++index)
    {
        const auto& draw = terrain_ground_draws_[index];
        const auto* graph = draw.surface ? get_terrain_graph(*draw.surface) : nullptr;
        draws += terrain_renderer_.submit_g_buffer(capture_pass.id, draw, graph, BGFX_STENCIL_NONE, set_values);
    }
    if(draws == 0)
    {
        return;
    }

    // Side by side into the one texture plants read.
    gfx::render_pass pack_pass("Foliage/Ground Pack");
    pack_pass.bind(foliage_ground_packed_.get());
    if(!foliage_ground_pack_program_->begin())
    {
        return;
    }
    gfx::set_texture(s_foliage_ground_color_, 0, foliage_ground_targets_[0]);
    gfx::set_texture(s_foliage_ground_normal_, 1, foliage_ground_targets_[1]);
    gfx::set_texture(s_foliage_ground_depth_, 2, foliage_ground_targets_[4]);
    bgfx::setState(gfx::clip_quad(1.0f) | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
    bgfx::submit(pack_pass.id, foliage_ground_pack_program_->native_handle());
    foliage_ground_pack_program_->end();

    foliage_ground_.texture = foliage_ground_packed_texture_;
    set_foliage_ground_rows(foliage_ground_, ground_camera.get_view_projection().get_matrix(), camera_position);
    foliage_ground_.is_ready = true;
}

auto deferred::make_foliage_ground_targets() -> bool
{
    if(foliage_ground_capture_ && foliage_ground_packed_)
    {
        return true;
    }
    const auto make_target = [](uint16_t width, bgfx::TextureFormat::Enum format, uint64_t flags)
    {
        return std::make_shared<gfx::texture>(width,
                                              FOLIAGE_GROUND_TEXELS,
                                              false,
                                              1,
                                              format,
                                              BGFX_TEXTURE_RT | BGFX_SAMPLER_UVW_CLAMP | flags);
    };
    // The G-buffer program's four targets (EncodeGBuffer), the base colour as sRGB bytes, and the depth; the map twice
    // as wide, filtered.
    std::vector<gfx::texture::ptr> targets = {make_target(FOLIAGE_GROUND_TEXELS, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_SRGB | BGFX_SAMPLER_POINT),
                                              make_target(FOLIAGE_GROUND_TEXELS, bgfx::TextureFormat::RGBA8, BGFX_SAMPLER_POINT),
                                              make_target(FOLIAGE_GROUND_TEXELS, bgfx::TextureFormat::RGBA8, BGFX_SAMPLER_POINT),
                                              make_target(FOLIAGE_GROUND_TEXELS, bgfx::TextureFormat::RGBA8, BGFX_SAMPLER_POINT),
                                              make_target(FOLIAGE_GROUND_TEXELS, bgfx::TextureFormat::D32F, BGFX_SAMPLER_POINT)};
    auto packed = make_target(uint16_t(2 * FOLIAGE_GROUND_TEXELS), bgfx::TextureFormat::RGBA8, 0);
    const bool is_valid = packed->is_valid() && std::all_of(targets.begin(),
                                                            targets.end(),
                                                            [](const gfx::texture::ptr& target)
                                                            {
                                                                return target->is_valid();
                                                            });
    if(!is_valid)
    {
        return false;
    }
    foliage_ground_targets_ = std::move(targets);
    foliage_ground_packed_texture_ = packed;
    foliage_ground_capture_ = std::make_shared<gfx::frame_buffer>(foliage_ground_targets_);
    foliage_ground_packed_ = std::make_shared<gfx::frame_buffer>(std::vector<gfx::texture::ptr>{packed});
    return true;
}

void deferred::bind_terrain_blend()
{
    if(current_run_ == nullptr)
    {
        terrain_renderer_.bind_blend(nullptr, math::vec3(0.0f));
        return;
    }
    auto& registry = *current_run_->scn.registry;
    const uint32_t frame = gfx::get_render_frame();
    // The terrain under the mesh being drawn, else under the camera.
    const math::vec3 at = terrain_blend_point_ ? *terrain_blend_point_ : current_run_->render_cam.get_position();
    const terrain_component* chosen = terrain_system::find_terrain_near(registry, at);
    const bool is_stale = terrain_blend_registry_ != &registry || terrain_blend_frame_ != frame || terrain_blend_terrain_ != chosen;
    if(is_stale)
    {
        terrain_blend_registry_ = &registry;
        terrain_blend_frame_ = frame;
        terrain_blend_terrain_ = chosen;
        terrain_blend_draw_ = {};
        if(chosen != nullptr)
        {
            terrain_blend_draw_.data = chosen->get_data();
            terrain_blend_draw_.origin = chosen->get_origin();
            terrain_renderer_.set_layers(terrain_blend_draw_, chosen->get_layers());
        }
    }
    terrain_renderer_.bind_blend(terrain_blend_draw_.data ? &terrain_blend_draw_ : nullptr, at);
}

auto deferred::has_terrain_sun_shadow_reader(const run_context& run, bool is_read_by_lighting) const -> bool
{
    return is_read_by_lighting || runs_gi(run) || debug_pass_ == debug_pass_terrain_sun_shadow;
}

auto deferred::wants_terrain_sun_shadow(const run_context& run) const -> bool
{
    return run.is_camera_run() && has_terrain_sun_shadow_reader(run, run.runs_shadow_step());
}

void deferred::update_terrain_sun_shadow(const run_context& run)
{
    terrain_sun_shadow_.reset();
    terrain_sun_shadow_sun_ = entt::null;
    is_terrain_sun_shadow_lit_ = false;
    terrain_sun_shadow_absence_ = nullptr;
    if(!wants_terrain_sun_shadow(run))
    {
        return;
    }
    if(!get_render_feature_support().is_available(render_feature::terrain_sun_shadow))
    {
        terrain_sun_shadow_absence_ = "This device cannot build the terrains' sun shadow map.";
        return;
    }
    if(!has_terrains(*run.scn.registry))
    {
        terrain_sun_shadow_absence_ = "The scene has no terrain.";
        return;
    }
    // Turned off, no map is built (terrain_system lets every scene's map go).
    const auto config = get_project_terrain_sun_shadow_settings();
    if(config.resolution == 0)
    {
        terrain_sun_shadow_absence_ = get_terrain_sun_shadow_absence(terrain_sun_shadow::status::off);
        return;
    }
    // Its height grid draws with the terrain renderer's programs, ahead of the frame's terrain draws that want them.
    terrain_renderer_.set_wanted(true);
    terrain_seen_frame_ = gfx::get_render_frame();
    // The terrains shadow the scene's sun, when it casts shadows.
    const auto sun = pipeline::find_scene_sun(run.scn, run.params.limits);
    if(!sun)
    {
        terrain_sun_shadow_absence_ = "The scene has no enabled directional light.";
        return;
    }
    if(!sun->settings.casts_shadows)
    {
        // The light's own setting, or the run's feature limits.
        terrain_sun_shadow_absence_ = sun->component->get_light().draws_shadows()
                                          ? "This view's graphics settings turn the sun's shadows off."
                                          : "The scene's strongest directional light casts no shadows.";
        return;
    }
    // The run's lighting reads the map when it draws shadows and every terrain that casts into it: a view that leaves
    // one out takes its shadow from the cascades alone, which leave it out too. Its GI cards and the debug view read the
    // map whatever it draws.
    const bool is_lit = run.runs_shadow_step() && are_casters_rendered(*run.scn.registry, run.culling.layers);
    if(!has_terrain_sun_shadow_reader(run, is_lit))
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Terrain/Sun Shadow");
    auto& shadow = engine::context().get_cached<terrain_system>().get_sun_shadow(*run.scn.registry);
    // The light travels along its z axis. The view's far canopy casts with the terrains: the first view each frame
    // builds the map, and the crowns stand where they do in the world whichever view's square holds them.
    const auto canopy = make_terrain_sun_shadow_canopy(find_foliage_far_canopy(run.rview));
    shadow.update(*run.scn.registry, terrain_renderer_, -sun->frame.z_unit_axis(), config, canopy ? &*canopy : nullptr);
    const auto* map = shadow.get_map();
    if(map == nullptr)
    {
        terrain_sun_shadow_absence_ = get_terrain_sun_shadow_absence(shadow.get_status());
        return;
    }
    terrain_sun_shadow_ = *map;
    terrain_sun_shadow_sun_ = sun->entity;
    is_terrain_sun_shadow_lit_ = is_lit;
}

auto deferred::get_lit_terrain_sun_shadow() const -> const terrain_sun_shadow::map*
{
    return terrain_sun_shadow_ && is_terrain_sun_shadow_lit_ ? &*terrain_sun_shadow_ : nullptr;
}

void deferred::gather_terrain_shadow_casters(const run_context& run)
{
    for(size_t i = 0; i < terrain_shadow_caster_count_; ++i)
    {
        terrain_shadow_casters_[i]->shadow_material.reset();
        terrain_shadow_casters_[i]->draw = nullptr;
    }
    terrain_shadow_caster_count_ = 0;
    release_terrain_draws(terrain_shadow_draws_, terrain_shadow_draw_count_);
    auto& registry = *run.scn.registry;
    if(!run.runs_shadow_step() || !has_terrains(registry))
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Terrain/Shadow Select");
    const camera& culling_cam = run.culling.cam;
    // Every draw first, then the casters that point into the list: it does not grow while they hold it.
    registry.view<terrain_component, active_component>().each(
        [&](auto entity, auto&& terrain, auto&& /*active*/)
        {
            if(!terrain.casts_shadows || !terrain.get_data() || !pipeline::is_on_rendered_layer(registry, entity, run.culling.layers))
            {
                return;
            }
            auto& draw = acquire_terrain_draw(terrain_shadow_draws_, terrain_shadow_draw_count_, terrain);
            // The camera's patches, wherever the light looks from: the shadow matches the ground the camera sees.
            terrain_renderer_.select(draw, culling_cam.get_position(), nullptr, terrain_renderer::get_project_error_allowance(culling_cam));
        });
    for(size_t index = 0; index < terrain_shadow_draw_count_; ++index)
    {
        const auto& draw = terrain_shadow_draws_[index];
        const terrain_layout& layout = draw.data->layout;
        for(uint32_t tile = 0; tile < layout.get_tile_count(); ++tile)
        {
            // What the tile draws, as a key: its data, where it is, which patches the camera chose there and, while they
            // morph, where the camera is.
            uint64_t key = XXH3_64bits_withSeed(&draw.data->key, sizeof(draw.data->key), tile);
            const float origin[3] = {draw.origin.x, draw.origin.y, draw.origin.z};
            key = XXH3_64bits_withSeed(origin, sizeof(origin), key);
            bool has_patches = false;
            bool is_morphing = false;
            for(const auto& patch : draw.patches)
            {
                if(patch.tile != tile)
                {
                    continue;
                }
                has_patches = true;
                is_morphing = is_morphing || is_patch_morphing(draw, patch);
                const uint32_t values[4] = {patch.level, patch.first_x, patch.first_z, patch.grid_quads};
                key = XXH3_64bits_withSeed(values, sizeof(values), key);
                const float reach[4] = {patch.reach.x, patch.reach.y, patch.reach.z, patch.reach.w};
                key = XXH3_64bits_withSeed(reach, sizeof(reach), key);
            }
            if(!has_patches)
            {
                continue;
            }
            if(is_morphing)
            {
                const float camera[3] = {std::floor(draw.lod_camera.x / TERRAIN_SHADOW_MORPH_STEP),
                                         std::floor(draw.lod_camera.y / TERRAIN_SHADOW_MORPH_STEP),
                                         std::floor(draw.lod_camera.z / TERRAIN_SHADOW_MORPH_STEP)};
                key = XXH3_64bits_withSeed(camera, sizeof(camera), key);
            }
            if(terrain_shadow_caster_count_ == terrain_shadow_casters_.size())
            {
                terrain_shadow_casters_.push_back(std::make_unique<terrain_shadow_caster>());
            }
            auto& caster = *terrain_shadow_casters_[terrain_shadow_caster_count_++];
            caster.renderer = &terrain_renderer_;
            caster.draw = &draw;
            caster.tile = tile;
            caster.shadow_material = draw.surface;
            caster.key = key;
            shadow::shadow_visibility_data entry;
            entry.world_bounds = get_tile_bounds(draw, tile);
            entry.geometry = &caster;
            instance_source_casters_.push_back(entry);
        }
    }
}

} // namespace rendering
} // namespace unravel
