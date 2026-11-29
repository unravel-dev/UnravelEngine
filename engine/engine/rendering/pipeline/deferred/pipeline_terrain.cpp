#include "pipeline_internal.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/rendering/material_graph/graph_material.h>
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
/// How far the camera moves, in metres, before a tile whose patches morph draws its shadow again.
constexpr float TERRAIN_SHADOW_MORPH_STEP = 0.25f;

/// Whether some vertex of @p patch of @p draw is morphing: its farthest LOD distance is in its level's morph band.
auto is_patch_morphing(const terrain_draw& draw, const terrain_patch& patch) -> bool
{
    const math::bbox box = terrain_renderer::get_patch_bounds(draw, patch);
    const math::vec3& camera = draw.lod_camera;
    const float dx = std::max(std::abs(box.min.x - camera.x), std::abs(box.max.x - camera.x));
    const float dz = std::max(std::abs(box.min.z - camera.z), std::abs(box.max.z - camera.z));
    return std::sqrt(dx * dx + dz * dz + camera.y * camera.y) >= terrain_renderer::get_morph_band(draw, patch.level).x;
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
    }
    count = 0;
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

auto deferred::terrain_shadow_caster::draws_own_shadow() const -> bool
{
    return true;
}

auto deferred::terrain_shadow_caster::submit_own_shadow(bgfx::ViewId view, uint64_t state, uint32_t stencil, bool linear, bool vsm) const
    -> bool
{
    return renderer->submit_shadow(view, *draw, tile, terrain_shadow_pack{linear, vsm}, state, stencil) > 0;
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
    registry.view<terrain_component, active_component>().each(
        [&](auto entity, auto&& terrain, auto&& /*active*/)
        {
            if(!terrain.get_data() || !pipeline::is_on_rendered_layer(registry, entity, run.render_mask))
            {
                return;
            }
            if(!run.cam.test_aabb(terrain.get_world_bounds()))
            {
                return;
            }
            auto& draw = acquire_terrain_draw(terrain_draws_, terrain_draw_count_, terrain);
            terrain_renderer_.select(draw, run.cam.get_position(), &run.cam.get_frustum());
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
            submit_graph_material(prog, *graph);
        }
    };
    for(size_t index = 0; index < terrain_draw_count_; ++index)
    {
        const auto& draw = terrain_draws_[index];
        const auto* graph = draw.surface ? get_terrain_graph(*draw.surface) : nullptr;
        stats_.terrain_draws += terrain_renderer_.submit_g_buffer(pass.id, draw, graph, set_values);
        stats_.drawn_terrain_patches += uint32_t(draw.patches.size());
    }
}

void deferred::bind_terrain_blend()
{
    if(current_run_ == nullptr)
    {
        terrain_renderer_.bind_blend(nullptr);
        return;
    }
    auto& registry = *current_run_->scn.registry;
    const uint32_t frame = gfx::get_render_frame();
    // The terrain under the mesh a capture draws, else under the camera.
    const math::vec3 at = terrain_blend_point_ ? *terrain_blend_point_ : current_run_->cam.get_position();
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
    terrain_renderer_.bind_blend(terrain_blend_draw_.data ? &terrain_blend_draw_ : nullptr);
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
    const math::vec3 camera_position = run.cam.get_position();
    // Every draw first, then the casters that point into the list: it does not grow while they hold it.
    registry.view<terrain_component, active_component>().each(
        [&](auto entity, auto&& terrain, auto&& /*active*/)
        {
            if(!terrain.casts_shadows || !terrain.get_data() || !pipeline::is_on_rendered_layer(registry, entity, run.render_mask))
            {
                return;
            }
            auto& draw = acquire_terrain_draw(terrain_shadow_draws_, terrain_shadow_draw_count_, terrain);
            // The camera's patches, wherever the light looks from: the shadow matches the ground the camera sees.
            terrain_renderer_.select(draw, camera_position, nullptr);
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
