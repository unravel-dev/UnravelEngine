#include "pipeline.h"
#include "bx/bx.h"
#include "engine/rendering/camera.h"
#include "glm/ext.hpp"
#include <engine/rendering/batch_collector.h>
#include <engine/rendering/model_render_records.h>
#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/components/layer_component.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/components/text_component.h>
#include <engine/ui/ecs/components/ui_document_component.h>

#include <engine/rendering/ecs/components/assao_component.h>
#include <engine/rendering/ecs/components/auto_exposure_component.h>
#include <engine/rendering/ecs/components/bloom_component.h>
#include <engine/rendering/ecs/components/fxaa_component.h>
#include <engine/rendering/ecs/components/taa_component.h>
#include <engine/rendering/ecs/components/tonemapping_component.h>
#include <engine/rendering/ecs/components/ssr_component.h>
#include <engine/rendering/ecs/components/gi_component.h>
#include <engine/rendering/ecs/components/ssil_component.h>
#include <engine/rendering/ecs/components/fog_component.h>
#include <engine/rendering/ecs/components/gtao_component.h>
#include <engine/rendering/pipeline/volume_resolver.h>
#include <engine/rendering/ecs/components/particle_emitter_component.h>
#include <engine/rendering/ecs/components/light_component.h>
#include <engine/rendering/shadow.h>
#include <engine/rendering/pipeline/passes/gi_radiance_cache.h>
#include <engine/rendering/pipeline/passes/pass_helpers.h>
#include <engine/rendering/gi/surface_cache_view.h>
#include <engine/rendering/ecs/systems/particle_system.h>
#include <engine/rendering/particles/ps/particle_gpu.h>
#include <engine/rendering/shader_buffer.h>
#include <engine/ui/ecs/systems/ui_system.h>
#include <engine/engine.h>
#include <RmlUi/Core/ElementDocument.h>

#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/material_graph/material_graph.h>
#include <engine/rendering/material_graph/material_graph_compiler.h>
#include <engine/rendering/material_graph/material_graph_library.h>
#include <base/hash.hpp>
#include <graphics/device_caps.h>
#include <graphics/format.h>
#include <graphics/graphics.h>
#include <logging/logging.h>
#include <graphics/vertex_decl.h>

#include <engine/profiler/profiler.h>
#include <concurrency/parallel.h>

#include <concurrency/concurrentqueue.h>

#include <algorithm>
#include <cstring>
#include <atomic>

namespace unravel
{
namespace rendering
{
namespace
{
/// The opaque depth soft particles fade against: this frame's Hi-Z first mip when the pipeline
/// built one, otherwise a copy of the depth buffer, made in a view before the particles' view.
/// The depth buffer itself is that view's depth target, so it cannot be sampled while they draw.
auto resolve_particle_scene_depth(gfx::render_view& rview, const gfx::texture::ptr& hiz_depth, depth_copy_pass& depth_copy)
    -> bgfx::TextureHandle
{
    if(hiz_depth)
    {
        return hiz_depth->native_handle();
    }
    const auto copy = depth_copy.run(rview,
                                     {.name = "PARTICLE_DEPTH",
                                      .source = rview.tex_find("DEPTH"),
                                      .sampler_flags = BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP,
                                      .pass_name = "Particles/Scene Depth Copy"});
    return copy ? copy->native_handle() : bgfx::TextureHandle(BGFX_INVALID_HANDLE);
}

/// Nearby point / spot lights a lit particle draw reads (particle_lighting.sh, PARTICLE_MAX_LIGHTS), and the
/// vec4s each takes in u_particle_lights.
constexpr size_t k_particle_max_lights = 4;
constexpr size_t k_particle_light_vec4s = k_particle_max_lights * 3;
/// SH coefficients of the sky's irradiance texture (IRRADIANCE_SH's first texels).
constexpr uint16_t k_irradiance_sh_coefficients = 9;
/// Stages of the lit particles' sky irradiance and sun shadow cascades (particle_lighting.sh).
constexpr uint8_t k_particle_irradiance_stage = 12;
constexpr uint8_t k_particle_shadow_stage = 8;
/// The volumetric fog's froxel column in the unlit draws (particle_shading.sh); the lit ones hold the sun's cascades
/// there.
constexpr uint8_t k_particle_fog_volume_stage = 8;
/// The scene reads a particle material's draw takes from the view.
constexpr uint32_t k_particle_scene_textures = material_scene_texture_color | material_scene_texture_depth;
/// Stages of what the translucency pass's surfaces read (mg_forward.sh): the sky SH, the probe, the sun's cascades
/// (4 from k_forward_shadow_stage), the fog's froxel column (lit, unlit) and the point and spot lights' shadow atlas.
constexpr uint8_t k_forward_irradiance_stage = 15;
constexpr uint8_t k_forward_probe_stage = 14;
constexpr uint8_t k_forward_shadow_stage = 10;
constexpr uint8_t k_forward_lit_fog_volume_stage = 9;
constexpr uint8_t k_forward_unlit_fog_volume_stage = 14;
constexpr uint8_t k_forward_light_shadow_stage = 8;
/// vec4s of u_fwd_light_shadows: a shadow record per light of a lit draw.
constexpr size_t k_forward_light_shadow_vec4s = k_particle_max_lights * fog_pass::light_shadow_vec4s;
static_assert(k_forward_light_shadow_vec4s == 72, "mg_forward.sh declares u_fwd_light_shadows[72]");
static_assert(k_particle_light_vec4s == 12, "pipeline::forward_light_pick holds 12 light vec4s");
/// vec4s of u_fwd_probe.
constexpr uint16_t k_forward_probe_vec4s = uint16_t(std::tuple_size_v<decltype(forward_probe::data)>);
static_assert(k_forward_probe_vec4s == 4, "mg_forward.sh declares u_fwd_probe[4]");
/// Cosine a point light's cone mask passes everything at (LocalLightSpotMask).
constexpr float k_point_light_cos_outer = -2.0f;

} // namespace

/// What lit particles take from the scene for one view (particle_lighting.sh).
struct particle_scene_lighting
{
    struct local_light
    {
        /// Position, 1 / range.
        math::vec4 placement{0.0f};
        /// Axis, cos outer half angle (k_point_light_cos_outer for a point light).
        math::vec4 cone{0.0f};
        /// Linear color x candela x pre-exposure, 1 / (cos inner - cos outer half angle).
        math::vec4 intensity{0.0f};
        float range = 0.0f;
        /// Candela, for picking the brightest lights of a draw.
        float candela = 0.0f;
        /// The light's map in the shadow atlas (fog_pass::find_light_shadow); null: unshadowed.
        const shadow::shadowmap_generator* shadow = nullptr;
        bool is_spot = false;
    };

    bgfx::TextureHandle irradiance = BGFX_INVALID_HANDLE;
    /// The direction the sun's light travels; w: its shadow cascades (0 = none read).
    math::vec4 sun_direction{0.0f, -1.0f, 0.0f, 0.0f};
    /// The sun's irradiance (linear, lux, pre-exposed); w: the stored depth offset of linear shadow maps.
    math::vec4 sun_color{0.0f};
    const shadow::shadowmap_generator* shadow = nullptr;
    float pre_exposure = 1.0f;
    std::vector<local_light> lights;
    /// The view origin of the passes that read this (gfx::set_view_origin): the lights' positions and the shadow
    /// matrices are packed as offsets from it.
    math::vec3 origin{0.0f};

    /// The share of its light the sun's shadows take away; it matters only while @ref shadow is set.
    auto get_sun_shadow_strength() const -> float
    {
        return shadow != nullptr ? shadow->get_strength() : 1.0f;
    }
};

namespace
{

/// The sky's SH stand-in (zero) and the sun shadow's (far depth: everything lit).
void create_particle_light_fallbacks(std::shared_ptr<gfx::texture>& no_sky, std::shared_ptr<gfx::texture>& no_shadow)
{
    const std::array<float, k_irradiance_sh_coefficients * 4> zero_sh{};
    no_sky = std::make_shared<gfx::texture>(k_irradiance_sh_coefficients,
                                            uint16_t(1),
                                            false,
                                            uint16_t(1),
                                            bgfx::TextureFormat::RGBA32F,
                                            BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP,
                                            bgfx::copy(zero_sh.data(), uint32_t(sizeof(zero_sh))));
    const float far_depth = 1.0f;
    no_shadow = std::make_shared<gfx::texture>(uint16_t(1),
                                               uint16_t(1),
                                               false,
                                               uint16_t(1),
                                               bgfx::TextureFormat::R32F,
                                               BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP,
                                               bgfx::copy(&far_depth, uint32_t(sizeof(far_depth))));
}

/// The sky, the strongest directional light (with its shadow when @p use_shadow_maps) and every point / spot
/// light, as lit particles read them: each light as @p limits render it, so the maps and their reader agree, faded
/// by its distance from @p viewer. With @p seen_in, only the local lights that reach into it. The passes that read them
/// draw around @p origin.
auto gather_particle_lighting(scene& scn,
                              gfx::render_view& rview,
                              float pre_exposure,
                              bool use_shadow_maps,
                              const feature_limits& limits,
                              const math::vec3& viewer,
                              const math::frustum* seen_in,
                              const math::vec3& origin) -> particle_scene_lighting
{
    particle_scene_lighting lighting;
    lighting.pre_exposure = pre_exposure;
    lighting.origin = origin;
    if(const auto& sky = rview.tex_find("IRRADIANCE_SH"))
    {
        lighting.irradiance = sky->native_handle();
    }
    if(const auto sun = pipeline::find_scene_sun(scn, limits))
    {
        const auto& light = sun->settings;
        lighting.shadow = use_shadow_maps ? sun->find_cascades() : nullptr;
        const float stored_depth_offset = light.shadow_params.depth == sm_depth::linear ? 0.5f : 0.0f;
        const math::vec3 color = sun->component->get_linear_color() * light.intensity * pre_exposure;
        const float cascades = lighting.shadow != nullptr ? float(light.directional_shadow_params.num_splits) : 0.0f;
        lighting.sun_direction = math::vec4(sun->frame.z_unit_axis(), cascades);
        lighting.sun_color = math::vec4(color, stored_depth_offset);
    }
    scn.registry->view<transform_component, light_component, active_component>().each(
        [&](auto e, auto&& transform_comp, auto&& light_comp, auto&& active)
        {
            if(!light_comp.is_enabled())
            {
                return;
            }
            auto light = limit_light(light_comp.get_light(), limits);
            if(light.type == light_type::directional)
            {
                return;
            }
            const auto world = light_component::get_light_frame(transform_comp.get_transform_global());
            light.fade_for_camera(world.get_position(), viewer);
            if(light.intensity <= 0.0f)
            {
                return;
            }
            if(seen_in != nullptr && !seen_in->test_sphere(light.compute_world_bounds_sphere(world.get_position(), world.z_unit_axis())))
            {
                return;
            }
            const math::vec3 color = light_comp.get_linear_color() * light.intensity * pre_exposure;
            particle_scene_lighting::local_light local;
            local.candela = light.intensity;
            if(light.type == light_type::spot)
            {
                const float cos_inner = math::cos(math::radians(light.spot_data.get_inner_angle() * 0.5f));
                const float cos_outer = math::cos(math::radians(light.spot_data.get_outer_angle() * 0.5f));
                local.range = light.spot_data.get_range();
                local.cone = math::vec4(world.z_unit_axis(), cos_outer);
                local.intensity = math::vec4(color, 1.0f / math::max(cos_inner - cos_outer, 1.0e-4f));
            }
            else
            {
                local.range = light.point_data.range;
                local.cone = math::vec4(0.0f, 0.0f, 1.0f, k_point_light_cos_outer);
                local.intensity = math::vec4(color, 1.0f);
            }
            local.placement = math::vec4(world.get_position(), 1.0f / math::max(local.range, 1.0e-4f));
            local.is_spot = light.type == light_type::spot;
            if(use_shadow_maps)
            {
                local.shadow = fog_pass::find_light_shadow(light_comp);
            }
            lighting.lights.push_back(local);
        });
    return lighting;
}

/// The (up to k_particle_max_lights) brightest local lights reaching @p bounds, packed for u_particle_lights; their
/// indices into lighting.lights into @p picked when given.
auto pick_particle_lights(const particle_scene_lighting& lighting,
                          const math::bbox& bounds,
                          std::array<math::vec4, k_particle_light_vec4s>& out,
                          std::array<size_t, k_particle_max_lights>* picked = nullptr) -> uint32_t
{
    struct candidate
    {
        size_t index;
        float score;
    };
    hpp::small_vector<candidate, 16> candidates;
    const math::vec3 center = bounds.get_center();
    for(size_t i = 0; i < lighting.lights.size(); ++i)
    {
        const auto& light = lighting.lights[i];
        const math::vec3 position(light.placement);
        const math::vec3 closest = math::clamp(position, bounds.min, bounds.max);
        if(math::distance(position, closest) > light.range)
        {
            continue;
        }
        candidates.push_back({i, light.candela / math::max(math::distance2(position, center), 1.0f)});
    }
    std::sort(candidates.begin(),
              candidates.end(),
              [](const candidate& a, const candidate& b)
              {
                  return a.score > b.score;
              });
    const uint32_t count = uint32_t(math::min(candidates.size(), k_particle_max_lights));
    for(uint32_t i = 0; i < count; ++i)
    {
        const auto& light = lighting.lights[candidates[i].index];
        if(picked != nullptr)
        {
            (*picked)[i] = candidates[i].index;
        }
        out[i * 3] = math::vec4(math::vec3(light.placement) - lighting.origin, light.placement.w);
        out[i * 3 + 1] = light.cone;
        out[i * 3 + 2] = light.intensity;
    }
    return count;
}

/// Closest distance, metres, below which an emitter's screen size stops growing (the camera is inside it).
constexpr float k_min_screen_size_distance = 0.01f;
/// Fastest camera motion particles stretch against, m/s: a cut would otherwise streak them for a frame.
constexpr float k_max_stretch_camera_speed = 50.0f;

/// The camera's velocity over the last frame (m/s), capped at k_max_stretch_camera_speed.
auto get_camera_velocity(const camera& camera, delta_t dt) -> math::vec3
{
    const float seconds = dt.count();
    if(seconds <= 0.0f)
    {
        return math::vec3(0.0f);
    }
    const math::vec3& previous = camera.get_prev_position();
    const math::vec3 velocity = (camera.get_position() - previous) / seconds;
    const float speed = math::length(velocity);
    return speed > k_max_stretch_camera_speed ? velocity * (k_max_stretch_camera_speed / speed) : velocity;
}

/// Whether every corner of @p bounds is a finite number.
auto is_finite(const math::bbox& bounds) -> bool
{
    for(int axis = 0; axis < 3; ++axis)
    {
        if(!std::isfinite(bounds.min[axis]) || !std::isfinite(bounds.max[axis]))
        {
            return false;
        }
    }
    return true;
}

/// How large an emitter's bounds look: their radius as a fraction of the view's height.
auto get_screen_size(const camera& camera, const math::bbox& bounds, const math::vec3& eye) -> float
{
    const float radius = math::length(bounds.get_extents());
    const float projection_scale = camera.get_projection()[1][1];
    if(camera.get_projection_mode() != projection_mode::perspective)
    {
        return radius * projection_scale;
    }
    const float distance = math::max(math::distance(eye, bounds.get_center()) - radius, k_min_screen_size_distance);
    return radius * projection_scale / distance;
}

/// The particle pass's targets: the light buffer and its depth, with the TAA reactive coverage (R8), cleared for
/// this frame, as the second color target.
auto acquire_particle_targets(gfx::render_view& rview, const gfx::frame_buffer::ptr& lbuffer_depth)
    -> gfx::frame_buffer::ptr
{
    const auto& color = lbuffer_depth->get_texture(0);
    const auto& depth = lbuffer_depth->get_texture(1);
    const auto& reactive = rview.tex_acquire_transient(
        "PARTICLE_REACTIVE",
        {.size = lbuffer_depth->get_size(), .format = bgfx::TextureFormat::R8, .flags = BGFX_TEXTURE_RT});
    const auto& reactive_fbo = rview.fbo_acquire_transient("PARTICLE_REACTIVE", {reactive});
    gfx::render_pass clear_pass("Particles/Reactive Clear");
    clear_pass.bind(reactive_fbo.get());
    clear_pass.clear(BGFX_CLEAR_COLOR, 0x00000000);
    return rview.fbo_acquire_transient("LBUFFER_PARTICLES", {color, reactive, depth});
}

/// The overdraw debug view's target: the particle layers per pixel (R16F, cleared for this frame) over the scene's
/// depth.
auto acquire_particle_overdraw_target(gfx::render_view& rview, const gfx::frame_buffer::ptr& lbuffer_depth)
    -> gfx::frame_buffer::ptr
{
    const auto& depth = lbuffer_depth->get_texture(1);
    const auto& overdraw = rview.tex_acquire_transient(
        "PARTICLE_OVERDRAW",
        {.size = lbuffer_depth->get_size(), .format = bgfx::TextureFormat::R16F, .flags = BGFX_TEXTURE_RT});
    const auto& fbo = rview.fbo_acquire_transient("PARTICLE_OVERDRAW", {overdraw, depth});
    gfx::render_pass clear_pass("Particles/Overdraw Clear");
    clear_pass.bind(fbo.get());
    clear_pass.clear(BGFX_CLEAR_COLOR, 0x00000000);
    return fbo;
}

/**
 * @brief What orders and batches one emitter's particle draw.
 *
 * Emitters draw by sort priority, then back to front by distance, whatever their blend mode: additive and
 * alpha-blended layers only composite correctly against each other in depth order (fire in front of smoke adds over
 * it, smoke in front of fire hides it). What the material binds only breaks ties, so neighbouring emitters that draw
 * alike coalesce into one draw, whose particles sort together.
 */
struct particle_draw_key
{
    particle_emitter_component* component;
    /// The material the emitter's particles draw with (particle_emitter_component::get_particle_material); null while
    /// it loads: nothing is drawn then. The blend mode is the material's.
    const graph_material* material;
    /// What a draw binds of the material (graph_material::get_draw_hash): emitters whose materials differ only in which
    /// object holds them, as two instances with the same overrides, draw together.
    uint64_t material_hash;
    ps_soa::blend_mode blend_mode;
    ps_soa::sort_mode sort_mode;
    ps_soa::particle_primitive primitive;
    ps_soa::particle_sort_backend backend;
    float distance;
    int32_t sort_priority;
    /// Drawn by the half-resolution pass (never for multiply blend).
    bool is_half_resolution;
    /// Also drawn by the velocity pass.
    bool writes_velocity;
    /// Screen size (get_screen_size) and live particles: the budget keeps the largest emitters.
    float significance;
    uint32_t particle_count;
    ps_soa::particle_lighting lighting;
};
using particle_draw_keys = hpp::small_vector<particle_draw_key, 16>;
using particle_batch_list = hpp::small_vector<ps_soa::render_batch, 16>;

/// A view's particle draws: the full-resolution, half-resolution and velocity pass batches.
struct particle_batch_lists
{
    particle_batch_list full;
    particle_batch_list half;
    particle_batch_list velocity;
    bool has_lit = false;
    /// What the batches' materials read of the scene behind them (material_scene_texture_bits: colour, depth).
    uint32_t scene_textures = 0;
};

/// The lighting an emitter's particles draw with: the emitter's Lighting for a material that is lit (its Base Color
/// then shows as the light the particle gives off where that says Unlit), and unlit for one whose Shading Model is
/// Unlit, as every filter's is.
auto get_particle_draw_lighting(const particle_emitter_component& emitter, const graph_material* material) -> ps_soa::particle_lighting
{
    if(material == nullptr || material->get_shading_model() == material_shading_model::unlit)
    {
        return ps_soa::particle_lighting::unlit;
    }
    return ps_soa::get_capped_lighting(emitter.get_lighting());
}


/// Whether @p material reads the copy of the lit scene, which only the full-resolution pass has behind it.
auto reads_scene_color(const graph_material* material) -> bool
{
    return material != nullptr && (material->get_scene_textures() & material_scene_texture_color) != 0;
}

/// The geometry an emitter draws: its primitive, or the strip its trail or ribbon mode needs.
auto get_drawn_primitive(const particle_emitter_component& emitter) -> ps_soa::particle_primitive
{
    switch(emitter.get_render_mode())
    {
        case ps_soa::render_mode::trail:
            return ps_soa::particle_primitive::trail;
        case ps_soa::render_mode::ribbon:
            return ps_soa::particle_primitive::ribbon;
        default:
            return emitter.get_primitive();
    }
}

auto make_particle_draw_key(particle_emitter_component& emitter,
                            float distance,
                            float significance,
                            uint32_t particle_count,
                            const ps_soa::particle_quality& quality) -> particle_draw_key
{
    const graph_material* material = emitter.get_particle_material();
    const ps_soa::blend_mode blend = material != nullptr ? get_particle_blend_mode(material->get_blend_mode()) : emitter.get_blend_mode();
    const bool is_multiply = blend == ps_soa::blend_mode::multiply;
    const bool wants_half_resolution = emitter.get_half_resolution() || quality.force_half_resolution;
    particle_draw_key key{};
    key.component = &emitter;
    key.material = material;
    key.material_hash = emitter.get_particle_material_hash();
    key.blend_mode = blend;
    key.sort_mode = emitter.get_sort_mode();
    key.primitive = get_drawn_primitive(emitter);
    key.backend = ps_soa::get_emitter_sort_backend(emitter.get_emitter_handle());
    key.distance = distance;
    key.sort_priority = emitter.get_sort_priority();
    // The half-size target cannot hold a multiply's filter, and has no copy of the lit scene behind it.
    key.is_half_resolution = wants_half_resolution && !is_multiply && !reads_scene_color(material);
    // A material draws its motion with its own variant, which it has only with Write Velocity.
    key.writes_velocity = emitter.get_write_velocity() && material != nullptr && material->writes_velocity();
    key.significance = significance;
    key.particle_count = particle_count;
    key.lighting = get_particle_draw_lighting(emitter, material);
    return key;
}

/// The view's particle budget: the emitters largest on screen are drawn while they fit. The largest is always
/// drawn, and one that does not fit leaves room for smaller ones after it.
void apply_particle_budget(particle_draw_keys& emitters, uint32_t budget, pipeline_stats& stats)
{
    if(budget == 0)
    {
        return;
    }
    std::stable_sort(emitters.begin(),
                     emitters.end(),
                     [](const particle_draw_key& a, const particle_draw_key& b)
                     {
                         return a.significance > b.significance;
                     });
    uint64_t spent = 0;
    particle_draw_keys kept;
    for(const particle_draw_key& emitter : emitters)
    {
        if(kept.empty() || spent + emitter.particle_count <= budget)
        {
            spent += emitter.particle_count;
            kept.push_back(emitter);
            continue;
        }
        stats.skipped_particle_emitters++;
        stats.skipped_particles += emitter.particle_count;
    }
    emitters = std::move(kept);
}

/// Draw order: sort priority, then back to front, then the material (so neighbours of one material batch).
void sort_particle_draw_keys(particle_draw_keys& emitters)
{
    std::sort(emitters.begin(),
              emitters.end(),
              [](const particle_draw_key& a, const particle_draw_key& b)
              {
                  if(a.sort_priority != b.sort_priority)
                  {
                      return a.sort_priority < b.sort_priority;
                  }
                  if(a.distance != b.distance)
                  {
                      // Back to front: farther first.
                      return a.distance > b.distance;
                  }
                  if(a.blend_mode != b.blend_mode)
                  {
                      return a.blend_mode < b.blend_mode;
                  }
                  return a.material_hash < b.material_hash;
              });
}

/// Whether @p next draws in the batch @p open started: materials that bind the same, and the same sort mode,
/// primitive, backend and sort priority (a change of any must not reorder what draws first); the color passes also
/// need the same blend, resolution and no lighting (lit emitters pick their lights where they are, so they draw on
/// their own). A ribbon threads one emitter's particles: it never shares its draw.
auto is_same_particle_batch(const particle_draw_key& open, const particle_draw_key& next, bool is_velocity) -> bool
{
    if(next.primitive == ps_soa::particle_primitive::ribbon)
    {
        return false;
    }
    const bool has_same_material = open.material_hash == next.material_hash && open.material != nullptr && next.material != nullptr &&
                                   open.material->binds_same_draw(*next.material);
    const bool has_same_geometry = has_same_material && open.sort_mode == next.sort_mode && open.primitive == next.primitive &&
                                   open.backend == next.backend && open.sort_priority == next.sort_priority;
    if(!has_same_geometry || is_velocity)
    {
        return has_same_geometry;
    }
    return open.blend_mode == next.blend_mode && open.is_half_resolution == next.is_half_resolution &&
           open.lighting == next.lighting && next.lighting == ps_soa::particle_lighting::unlit;
}

/// The batch of the run of @p count emitters from @p first in @p handles that @p key opened.
auto make_particle_batch(const particle_draw_key& key,
                         const std::vector<ps_soa::emitter_handle>& handles,
                         uint32_t first,
                         uint32_t count,
                         bool is_velocity) -> ps_soa::render_batch
{
    ps_soa::render_batch batch;
    batch.emitters = handles.data() + first;
    batch.count = count;
    batch.material = key.material;
    batch.blend_mode = key.blend_mode;
    batch.primitive = key.primitive;
    batch.lighting = is_velocity ? ps_soa::particle_lighting::unlit : key.lighting;
    batch.sort_priority = key.sort_priority;
    batch.distance = key.distance;
    return batch;
}

/**
 * @brief The view's draws: one batch per run of neighbouring emitters that may share a draw (is_same_particle_batch),
 * for the color passes and again for the velocity pass. @p handles holds the batches' emitters.
 */
auto build_particle_batches(const particle_draw_keys& emitters, std::vector<ps_soa::emitter_handle>& handles)
    -> particle_batch_lists
{
    struct batch_range
    {
        uint32_t first = 0;
        uint32_t count = 0;
        const particle_draw_key* key = nullptr;
        bool is_velocity = false;
    };
    handles.clear();
    hpp::small_vector<batch_range, 16> ranges;
    for(const bool is_velocity : {false, true})
    {
        const particle_draw_key* open = nullptr;
        for(const auto& emitter : emitters)
        {
            const auto handle = emitter.component->get_emitter_handle();
            const bool is_drawn = !is_velocity || emitter.writes_velocity;
            // An emitter whose material has not loaded yet draws nothing.
            if(!is_drawn || !ps_soa::is_valid(handle) || emitter.material == nullptr)
            {
                continue;
            }
            if(open == nullptr || !is_same_particle_batch(*open, emitter, is_velocity))
            {
                ranges.push_back({uint32_t(handles.size()), 0, &emitter, is_velocity});
                open = &emitter;
            }
            handles.push_back(handle);
            ranges.back().count++;
        }
    }
    // The handles are all in: the batches point into their final storage.
    particle_batch_lists lists;
    for(const auto& range : ranges)
    {
        const ps_soa::render_batch batch = make_particle_batch(*range.key, handles, range.first, range.count, range.is_velocity);
        lists.has_lit = lists.has_lit || batch.lighting != ps_soa::particle_lighting::unlit;
        // A particle reads the scene's colour and depth as they are: the blurred copy a rough refracting mesh reads
        // is not made for it.
        lists.scene_textures |= batch.material->get_scene_textures() & k_particle_scene_textures;
        auto& list = range.is_velocity ? lists.velocity : range.key->is_half_resolution ? lists.half : lists.full;
        list.push_back(batch);
    }
    return lists;
}

/// Counts @p emitter's particles as active and, when it advanced, simulated.
void count_particle_emitter(const particle_emitter_component& emitter, uint32_t particle_count, pipeline_stats& stats)
{
    stats.active_particle_emitters++;
    stats.active_particles += particle_count;
    if(emitter.is_simulated())
    {
        stats.simulated_particle_emitters++;
        stats.simulated_particles += particle_count;
    }
}

/// Starts the particle counts of a view over.
void reset_particle_stats(pipeline_stats& stats)
{
    stats.active_particle_emitters = 0;
    stats.simulated_particle_emitters = 0;
    stats.drawn_particle_emitters = 0;
    stats.active_particles = 0;
    stats.simulated_particles = 0;
    stats.drawn_particles = 0;
    stats.drawn_particles_batches = 0;
    stats.skipped_particle_emitters = 0;
    stats.skipped_particles = 0;
    stats.sorted_particle_keys = 0;
    stats.scene_collision_particles = 0;
    stats.gi_lit_particle_emitters = 0;
}

/// What a culling view makes of an emitter's sprites, trails and ribbons, before the view's particle budget.
struct particle_emitter_view
{
    /// Its bounds, with its particles' stretch against the camera, are in the frustum.
    bool is_in_view = false;
    /// In view, within its max draw distance and no smaller on screen than the project allows.
    bool is_drawn = false;
    /// Those bounds, and the share of the view's height they cover (get_screen_size).
    math::bbox bounds;
    float significance = 0.0f;
};

auto view_particle_emitter(const particle_emitter_component& emitter,
                           const camera& camera,
                           float camera_speed,
                           const ps_soa::particle_quality& quality) -> particle_emitter_view
{
    particle_emitter_view view;
    view.bounds = emitter.get_world_bounds();
    const auto handle = emitter.get_emitter_handle();
    if(ps_soa::is_valid(handle))
    {
        view.bounds.inflate(ps_soa::get_camera_stretch_reach(handle, camera_speed));
    }
    // A degenerate emitter (a non-finite transform) has nothing to draw and would break the sorts.
    view.is_in_view = is_finite(view.bounds) && camera.test_aabb(view.bounds);
    if(!view.is_in_view)
    {
        return view;
    }
    const auto eye = camera.get_position();
    const float max_draw_distance = emitter.get_max_draw_distance();
    view.significance = get_screen_size(camera, view.bounds, eye);
    const bool is_too_far =
        max_draw_distance > 0.0f && math::distance(eye, math::clamp(eye, view.bounds.min, view.bounds.max)) > max_draw_distance;
    const bool is_too_small = quality.min_screen_size > 0.0f && view.significance < quality.min_screen_size;
    view.is_drawn = !is_too_far && !is_too_small;
    return view;
}

/**
 * @brief The quad emitters @p culling draws, by the draw key, sorted by their distance from @p eye: enabled, on a
 * rendered layer, in the frustum (their stretch against the camera, over the frame of @p dt, included), within their
 * max draw distance, large enough on screen and within the budget.
 * Mesh emitters only count (the scene's geometry draws them). Every drawn or in-view emitter is marked rendered
 * (renderer-based culling keeps it running).
 */
auto gather_particle_emitters(scene& scn,
                              const math::vec3& eye,
                              const culling_view& culling,
                              delta_t dt,
                              pipeline_stats& stats) -> particle_draw_keys
{
    APP_SCOPE_PERF("Rendering/Particle Pass/Cull Emitters");
    const float camera_speed = math::length(get_camera_velocity(culling.cam, dt));
    const ps_soa::particle_quality& quality = ps_soa::get_quality();
    const auto frame = uint64_t(gfx::get_render_frame());
    particle_draw_keys emitters;
    scn.registry->view<transform_component, particle_emitter_component, active_component>().each(
        [&](auto e, auto&& /*transform_comp*/, auto&& emitter, auto&& /*active*/)
        {
            if(!emitter.is_enabled() || !pipeline::is_on_rendered_layer(*scn.registry, e, culling.layers))
            {
                return;
            }
            const uint32_t particle_count = emitter.get_num_particles();
            count_particle_emitter(emitter, particle_count, stats);
            if(emitter.get_render_mode() == ps_soa::render_mode::mesh)
            {
                // Mesh particles are drawn with the scene's geometry (the deferred pipeline).
                if(emitter.is_mesh_render() && culling.cam.test_aabb(emitter.get_mesh_bounds()))
                {
                    stats.drawn_particle_emitters++;
                    stats.drawn_particles += particle_count;
                }
                return;
            }
            const particle_emitter_view view = view_particle_emitter(emitter, culling.cam, camera_speed, quality);
            if(!view.is_in_view)
            {
                return;
            }
            // Beyond its max draw distance, or smaller on screen than the project allows, an emitter is not drawn,
            // and renderer-based culling freezes it.
            if(!view.is_drawn)
            {
                stats.skipped_particle_emitters++;
                stats.skipped_particles += particle_count;
                return;
            }
            if(particle_count == 0)
            {
                // Nothing to draw yet, but in view: renderer-based culling keeps it running.
                emitter.set_last_render_frame(frame);
                return;
            }
            const float distance = math::distance2(view.bounds.get_center(), eye);
            emitters.push_back(make_particle_draw_key(emitter, distance, view.significance, particle_count, quality));
        });
    for(const auto& emitter : emitters)
    {
        // Renderer-based culling feedback (same as model_component), before the budget: an emitter the budget leaves
        // out is still in view and keeps running, so it does not resume stale when it fits again.
        emitter.component->set_last_render_frame(frame);
    }
    apply_particle_budget(emitters, quality.max_drawn_particles, stats);
    return emitters;
}

/// The view's distance field for @p view to collide particles with, when the view has one that is ready to sample.
void set_collision_distance_field(const gfx::render_view& rview, ps_soa::scene_collision_view& view)
{
    const auto* view_cache = rview.data().try_get<surface_cache_view>(surface_cache_view::view_key);
    if(view_cache == nullptr || !view_cache->get_clipmap_gpu().is_valid())
    {
        return;
    }
    const global_sdf_clipmap_gpu& field = view_cache->get_clipmap_gpu();
    // The sampling uniform's w says whether the field holds the scene yet.
    constexpr size_t usable_component = 3;
    if(field.get_sampling_params()[usable_component] <= 0.0f)
    {
        return;
    }
    view.distance_field = field.get_texture()->native_handle();
    view.distance_field_levels = field.get_level_params();
    view.distance_field_params = field.get_sampling_params();
}

/**
 * @brief The particles of the view's emitters that collide with scene surfaces touch what the view shows: its depth
 * and normals, or its distance field where the project asks for that and the view has one. Runs in a view of its own
 * before the particles' draws.
 * @return The particles tested.
 */
auto collide_particles_with_scene(const camera& camera,
                                  gfx::render_view& rview,
                                  const particle_draw_keys& emitters,
                                  std::vector<ps_soa::emitter_handle>& handles) -> uint32_t
{
    const ps_soa::scene_collision source = ps_soa::get_quality().scene_collision;
    if(source == ps_soa::scene_collision::off || !ps_soa::can_collide_with_scene())
    {
        return 0;
    }
    // The view keeps its pass whether or not an emitter in it collides this frame, so the views after it keep their
    // places. A frame that dispatches nothing leaves it untouched: an empty view of its own would still be a pass
    // over the window on a tile-based GPU.
    gfx::render_pass pass("Particles/Scene Collision");
    handles.clear();
    for(const auto& emitter : emitters)
    {
        const auto handle = emitter.component->get_emitter_handle();
        if(ps_soa::is_valid(handle) && ps_soa::collides_with_scene(handle))
        {
            handles.push_back(handle);
        }
    }
    if(handles.empty())
    {
        return 0;
    }
    APP_SCOPE_PERF("Rendering/Particle Pass/Scene Collision");
    ps_soa::scene_collision_view view;
    const auto& depth = rview.tex_find("DEPTH");
    const auto& normals = rview.tex_find("GBUFFER_1");
    if(depth && normals)
    {
        view.depth = depth->native_handle();
        view.normals = normals->native_handle();
    }
    if(source == ps_soa::scene_collision::distance_field)
    {
        set_collision_distance_field(rview, view);
    }
    camera.set_pass_view_proj(pass, camera.get_projection());
    view.view = pass.id;
    return ps_soa::collide_with_scene(view, handles.data(), uint32_t(handles.size()));
}

/// Whether any of the view's emitters fades softly into the scene (the pass then needs the scene's depth).
auto has_soft_particles(const particle_draw_keys& emitters) -> bool
{
    return std::any_of(emitters.begin(),
                       emitters.end(),
                       [](const particle_draw_key& emitter)
                       {
                           return emitter.component->get_soft_fade_distance() > 0.0f;
                       });
}

} // namespace
auto pipeline::init(rtti::context& ctx) -> bool
{
    cache_entity_ = cache_registry_.create();

    const auto report_pass = [](const char* name, bool is_loaded)
    {
        if(!is_loaded)
        {
            APPLOG_ERROR("The {} pass did not load its programs. It draws nothing until its shaders load.", name);
        }
    };
    // A compute program cannot load without compute: there the render features report what is off.
    const bool has_compute = gfx::get_device_caps().has_compute;
    const auto report_compute_pass = [&](const char* name, bool is_loaded)
    {
        report_pass(name, is_loaded || !has_compute);
    };
    // Nor do the compute shaders of a feature the device does not run (render_feature_support::runs_shader).
    const auto& support = get_render_feature_support();
    const auto report_feature_pass = [&](const char* name, render_feature feature, bool is_loaded)
    {
        report_pass(name, is_loaded || !support.is_available(feature));
    };
    report_feature_pass("reflection probe prefilter", render_feature::reflection_probe_prefilter, prefilter_pass_.init(ctx));
    report_pass("blit", blit_pass_.init(ctx));
    report_pass("depth copy", depth_copy_pass_.init(ctx));
    report_pass("decals", decal_pass_.init(ctx));
    report_pass("post-process materials", post_material_pass_.init(ctx));
    report_pass("masks", mask_pass_.init(ctx));
    report_pass("upscale", upscale_pass_.init(ctx));
    report_pass("coverage alpha", coverage_alpha_pass_.init(ctx));
    report_pass("Perez sky", atmospheric_pass_perez_.init(ctx));
    report_pass("skybox", atmospheric_pass_skybox_.init(ctx));
    report_feature_pass("auto exposure", render_feature::auto_exposure, auto_exposure_pass_.init(ctx));
    report_pass("bloom", bloom_pass_.init(ctx));
    report_pass("FXAA", fxaa_pass_.init(ctx));
    // Before the particle programs: they read the fog's uniforms, which it creates.
    report_pass("fog", fog_pass_.init(ctx));
    report_pass("TAA", taa_pass_.init(ctx));
    report_pass("tonemapping", tonemapping_pass_.init(ctx));
    report_feature_pass("ASSAO", render_feature::assao, assao_pass_.init(ctx));
    report_feature_pass("SSR", render_feature::screen_space_reflections, ssr_pass_.init(ctx));
    report_feature_pass("Hi-Z", render_feature::hiz, hiz_pass_.init(ctx));
    report_feature_pass("SSIL", render_feature::screen_space_indirect_lighting, ssil_pass_.init(ctx));
    report_feature_pass("GTAO", render_feature::gtao, gtao_pass_.init(ctx));
    report_feature_pass("GI distance field", render_feature::global_illumination, gi_clipmap_compose_pass_.init(ctx));
    report_feature_pass("temporal probe", render_feature::temporal_probe, temporal_probe_pass_.init(ctx));
    report_feature_pass("GI gather", render_feature::global_illumination, gi_gather_pass_.init(ctx));
    report_feature_pass("GI surface cache", render_feature::global_illumination, gi_surface_cache_pass_.init(ctx));
    report_feature_pass("GI visualization", render_feature::global_illumination, gi_visualize_pass_.init(ctx));
    report_compute_pass("shader print", shader_print_.init(ctx));
    report_feature_pass("GI reflection", render_feature::global_illumination, gi_reflection_pass_.init(ctx));
    report_pass("scene history", scene_history_pass_.init(ctx));
    report_pass("half-resolution particle", particle_half_res_pass_.init(ctx));

    auto& am = ctx.get_cached<asset_manager>();

    auto load_program = [&](const std::string& vs, const std::string& fs)
    {
        auto vs_shader = am.get_asset<gfx::shader>("engine:/data/shaders/" + vs + ".eshader");
        auto fs_shadfer = am.get_asset<gfx::shader>("engine:/data/shaders/" + fs + ".eshader");

        return std::make_unique<gpu_program>(vs_shader, fs_shadfer);
    };

    const auto load_particle_program = [&](const std::string& vs_variant, const std::string& fs, const std::string& fs_variant)
    {
        auto vs_shader = am.get_asset<gfx::shader>("engine:/data/shaders/particles/vs_particle.eshader");
        auto fs_shader = am.get_asset<gfx::shader>("engine:/data/shaders/particles/" + fs + ".eshader");
        const std::string variant = get_shader_buffer_variant(vs_variant, ps_soa::get_particle_data_storage());
        return std::make_unique<gpu_program>(vs_shader, variant, fs_shader, fs_variant);
    };
    constexpr auto default_variant = gfx::shader::DEFAULT_VARIANT;

    // Uniforms before programs (GL uniform order contract, gpu_program.h): the particles' own are made at their
    // materials' first draws.
    particle_pre_exposure_uniform_ = std::make_shared<gfx::uniform>("u_pre_exposure", bgfx::UniformType::Vec4);
    particle_prev_view_proj_uniform_ = std::make_shared<gfx::uniform>("u_prev_view_proj", bgfx::UniformType::Mat4);
    particle_sun_direction_uniform_ = std::make_shared<gfx::uniform>("u_particle_sun_direction", bgfx::UniformType::Vec4);
    particle_sun_color_uniform_ = std::make_shared<gfx::uniform>("u_particle_sun_color", bgfx::UniformType::Vec4);
    particle_lighting_uniform_ = std::make_shared<gfx::uniform>("u_particle_lighting", bgfx::UniformType::Vec4);
    particle_lights_uniform_ =
        std::make_shared<gfx::uniform>("u_particle_lights", bgfx::UniformType::Vec4, uint16_t(k_particle_light_vec4s));
    particle_irradiance_sampler_ = std::make_shared<gfx::uniform>("s_particle_irradiance", bgfx::UniformType::Sampler);
    create_particle_light_fallbacks(particle_no_sky_, particle_no_shadow_);
    // The translucency pass's surfaces (mg_forward.sh): their programs are made at their first draw, after these.
    forward_sun_direction_uniform_ = std::make_shared<gfx::uniform>("u_fwd_sun_direction", bgfx::UniformType::Vec4);
    forward_sun_color_uniform_ = std::make_shared<gfx::uniform>("u_fwd_sun_color", bgfx::UniformType::Vec4);
    forward_lighting_uniform_ = std::make_shared<gfx::uniform>("u_fwd_lighting", bgfx::UniformType::Vec4);
    forward_lights_uniform_ =
        std::make_shared<gfx::uniform>("u_fwd_lights", bgfx::UniformType::Vec4, uint16_t(k_particle_light_vec4s));
    forward_probe_uniform_ = std::make_shared<gfx::uniform>("u_fwd_probe", bgfx::UniformType::Vec4, k_forward_probe_vec4s);
    forward_probe_inv_world_uniform_ = std::make_shared<gfx::uniform>("u_fwd_probe_inv_world", bgfx::UniformType::Mat4);
    forward_irradiance_sampler_ = std::make_shared<gfx::uniform>("s_fwd_irradiance", bgfx::UniformType::Sampler);
    forward_probe_sampler_ = std::make_shared<gfx::uniform>("s_fwd_probe", bgfx::UniformType::Sampler);
    forward_fog_volume_sampler_ = std::make_shared<gfx::uniform>("s_fwd_fog_volume", bgfx::UniformType::Sampler);
    forward_scene_color_sampler_ = std::make_shared<gfx::uniform>("s_fwd_scene_color", bgfx::UniformType::Sampler);
    forward_scene_depth_sampler_ = std::make_shared<gfx::uniform>("s_fwd_scene_depth", bgfx::UniformType::Sampler);
    forward_scene_blurred_sampler_ = std::make_shared<gfx::uniform>("s_fwd_scene_blurred", bgfx::UniformType::Sampler);
    forward_gi_uniform_ = std::make_shared<gfx::uniform>("u_fwd_gi", bgfx::UniformType::Vec4);
    forward_gi_reflection_sampler_ = std::make_shared<gfx::uniform>("s_fwd_gi_reflection", bgfx::UniformType::Sampler);
    forward_gi_region_uniform_ = std::make_shared<gfx::uniform>("u_fwd_gi_region", bgfx::UniformType::Vec4);
    forward_gi_layer_uniform_ = std::make_shared<gfx::uniform>("u_fwd_gi_layer", bgfx::UniformType::Vec4);
    forward_gi_layer_depth_sampler_ = std::make_shared<gfx::uniform>("s_fwd_gi_layer_depth", bgfx::UniformType::Sampler);
    forward_light_shadow_atlas_sampler_ = std::make_shared<gfx::uniform>("s_fwd_light_shadow_atlas", bgfx::UniformType::Sampler);
    forward_light_shadows_uniform_ =
        std::make_shared<gfx::uniform>("u_fwd_light_shadows", bgfx::UniformType::Vec4, uint16_t(k_forward_light_shadow_vec4s));
    scene_downsample_sampler_ = std::make_shared<gfx::uniform>("s_scene", bgfx::UniformType::Sampler);
    scene_downsample_params_ = std::make_shared<gfx::uniform>("u_downsample_params", bgfx::UniformType::Vec4);
    forward_scene_uniform_ = std::make_shared<gfx::uniform>("u_fwd_scene", bgfx::UniformType::Vec4);
    oit_accum_sampler_ = std::make_shared<gfx::uniform>("s_oit_accum", bgfx::UniformType::Sampler);
    oit_weight_sampler_ = std::make_shared<gfx::uniform>("s_oit_weight", bgfx::UniformType::Sampler);
    oit_params_uniform_ = std::make_shared<gfx::uniform>("u_oit_params", bgfx::UniformType::Vec4);
    oit_composite_program_ = load_program("vs_clip_quad", "translucency/fs_oit_composite");
    scene_downsample_program_ = load_program("vs_clip_quad", "translucency/fs_scene_downsample");
    const std::array<uint8_t, 4 * 6> black_cube{};
    forward_no_probe_ = std::make_shared<gfx::texture>(uint16_t(1),
                                                       false,
                                                       uint16_t(1),
                                                       bgfx::TextureFormat::RGBA8,
                                                       BGFX_SAMPLER_UVW_CLAMP,
                                                       bgfx::copy(black_cube.data(), uint32_t(sizeof(black_cube))));
    particle_overdraw_program_ = load_particle_program(default_variant, "fs_particle_overdraw", default_variant);
    // What a material's particle draws read (mg_particle.sh), before their programs, which are made at their first
    // draw.
    particle_clip_planes_uniform_ = std::make_shared<gfx::uniform>("u_camera_clip_planes", bgfx::UniformType::Vec4);
    particle_scene_uniform_ = std::make_shared<gfx::uniform>("u_particle_scene", bgfx::UniformType::Vec4);
    particle_scene_color_sampler_ = std::make_shared<gfx::uniform>("s_particle_scene_color", bgfx::UniformType::Sampler);
    particle_material_programs_.init(am.get_asset<gfx::shader>("engine:/data/shaders/particles/vs_particle.eshader"),
                                     material_domain::surface,
                                     false);
    const shader_buffer_storage particle_storage = ps_soa::get_particle_data_storage();
    particle_material_variants_ = {get_shader_buffer_variant("graph", particle_storage),
                                   get_shader_buffer_variant("graph_lit", particle_storage),
                                   get_shader_buffer_variant("graph_velocity", particle_storage),
                                   "graph_lit_gi"};
    world_quad_program_ = load_program("rmlui_world/vs_world_quad", "rmlui_world/fs_world_quad");

    return true;
}

namespace
{
// LOD levels added on top of the main-view selection when rendering shadow maps.
std::atomic<float> shadow_lod_bias{1.0f};
} // namespace

auto pipeline::get_shadow_lod_bias() -> float
{
    return shadow_lod_bias.load(std::memory_order_relaxed);
}

void pipeline::set_shadow_lod_bias(float bias)
{
    shadow_lod_bias.store(bias, std::memory_order_relaxed);
}

namespace
{
/// Fewest models of a view opened across the frame pool: for fewer, waking the pool costs more than opening them.
constexpr size_t MIN_PARALLEL_OPENS = 384;

/// Whether @p record is of a model that @p query asks for, on one of the layers of @p render_mask.
auto is_queried_model(const model_cull_record& record, pipeline::visibility_flags query, const layer_mask& render_mask) -> bool
{
    return record.is_on(render_mask) && ((query & pipeline::visibility_query::is_static) == 0 || record.is_static) &&
           ((query & pipeline::visibility_query::is_shadow_caster) == 0 || record.casts_shadow);
}

/// Whether a view sees a box (spatial::group_test).
struct view_test
{
    const math::frustum& frustum;

    auto operator()(const math::bbox& bounds, uint8_t /*candidates*/) const -> uint8_t
    {
        return frustum.test_aabb(bounds) ? 1 : 0;
    }

    auto holds(const math::bbox& bounds, uint8_t /*is_in_view*/) const -> bool
    {
        return frustum.classify_aabb(bounds) == math::volume_query::inside;
    }
};

/// Counts the models of @p records that @p query asks for, and their submeshes: @p visible, which @p culling draws, and
/// the others.
void count_culled_models(const model_render_records& records,
                         const visibility_set_models_t& visible,
                         const culling_view& culling,
                         pipeline::visibility_flags query,
                         pipeline_stats& counts)
{
    APP_SCOPE_PERF("Rendering/Count Culled Models");
    const auto get_slot = [](size_t index)
    {
        return uint32_t(index);
    };
    // In the order of the slots, as the records are.
    auto next_visible = visible.begin();
    for(uint32_t slot = 0; slot < records.get_slot_count(); ++slot)
    {
        records.prefetch_draws(get_slot, slot);
        submesh_counts submeshes;
        if(next_visible != visible.end() && next_visible->slot == slot)
        {
            submeshes = records.count_submeshes(slot, next_visible->lod_data.current_lod_index, &culling.cam);
            ++next_visible;
        }
        else if(const auto* record = records.find(slot); record != nullptr && is_queried_model(*record, query, culling.layers))
        {
            submeshes = records.count_submeshes(slot, 0, nullptr);
        }
        counts.visible_submeshes += submeshes.visible;
        counts.culled_submeshes += submeshes.culled;
        // A model with nothing to draw is in neither count.
        counts.visible_models += submeshes.visible > 0 ? 1 : 0;
        counts.culled_models += submeshes.visible == 0 && submeshes.culled > 0 ? 1 : 0;
    }
}
} // namespace

auto pipeline::gather_visible_models(scene& scn,
                                     const culling_view& culling,
                                     visibility_flags query,
                                     delta_t dt,
                                     pipeline_stats* counts) -> visibility_set_models_t
{
    APP_SCOPE_PERF("Rendering/Cull Models");
    static const std::string thread_name = "Rendering/Cull Models Thread";
    const auto& records = model_render_records::get_current(*scn.registry);
    const camera& cam = culling.cam;
    // Resolves what the camera caches at its first use (the projection with it), which the tasks may not do.
    const view_test is_in_view{cam.get_frustum()};
    const uint64_t frame = gfx::get_render_frame();

    records.get_index().query(is_in_view, view_hits_);
    culled_models_.clear();
    view_hits_.for_each(
        [&](uint32_t slot, uint8_t /*is_in_view*/)
        {
            culled_models_.push_back({slot, nullptr});
        });
    // No task writes what another one does, and the models stay in the order of their slots, the same every frame.
    poolstl::for_each_par_if(culled_models_.size() >= MIN_PARALLEL_OPENS,
                             culled_models_.begin(),
                             culled_models_.end(),
                             [&](culled_model& found)
                             {
                                 const auto& record = *records.find(found.slot);
                                 if(!is_queried_model(record, query, culling.layers) ||
                                    record.is_too_small(compute_bounds_screen_radius_squared(record.world_bounds, cam)))
                                 {
                                     return;
                                 }
                                 // Only a model that draws is opened. Its mesh may be read, which takes a registered
                                 // thread.
                                 tpp::this_thread::register_this_thread(thread_name, true);
                                 auto& model_comp = scn.registry->get<model_component>(records.get_entity(found.slot));
                                 found.lods = model_comp.update_view_lod(cam, frame, dt.count());
                             });

    visibility_set_models_t visible;
    visible.reserve(culled_models_.size());
    for(const auto& found : culled_models_)
    {
        if(found.lods != nullptr)
        {
            visible.push_back({scn.create_handle(records.get_entity(found.slot)), found.slot, *found.lods});
        }
    }
    if(counts != nullptr)
    {
        count_culled_models(records, visible, culling, query, *counts);
    }
    return visible;
}

auto pipeline::create_run_params(entt::handle camera_ent) const -> rendering::pipeline::run_params
{
    rendering::pipeline::run_params params;

    if(auto assao_comp = camera_ent.try_get<assao_component>(); assao_comp && assao_comp->enabled)
    {
        params.fill_assao_params = [camera_ent](assao_pass::run_params& params)
        {
            if(auto assao_comp = camera_ent.try_get<assao_component>())
            {
                params.params = assao_comp->settings;
            }
        };
    }
    
    if(auto ae_comp = camera_ent.try_get<auto_exposure_component>(); ae_comp && ae_comp->enabled)
    {
        params.fill_auto_exposure_params = [camera_ent](auto_exposure_pass::run_params& params)
        {
            if(auto ae_comp = camera_ent.try_get<auto_exposure_component>())
            {
                params.config = ae_comp->settings;
            }
        };
    }
    if(auto bloom_comp = camera_ent.try_get<bloom_component>(); bloom_comp && bloom_comp->enabled)
    {
        params.fill_bloom_params = [camera_ent](bloom_pass::run_params& params)
        {
            if(auto bloom_comp = camera_ent.try_get<bloom_component>())
            {
                params.config = bloom_comp->settings;
            }
        };
    }
    if(auto tonemapping_comp = camera_ent.try_get<tonemapping_component>(); tonemapping_comp && tonemapping_comp->enabled)
    {
        params.fill_hdr_params = [camera_ent](tonemapping_pass::run_params& params)
        {
            if(auto tonemapping_comp = camera_ent.try_get<tonemapping_component>())
            {
                params.config = tonemapping_comp->settings;
            }
        };
    }
    else
    {
        // Always set up tonemapping params but with disabled method if component is disabled
        params.fill_hdr_params = [camera_ent](tonemapping_pass::run_params& params)
        {
            params.config.method = tonemapping_method::none;
        };
    }
    
    if(auto taa_comp = camera_ent.try_get<taa_component>(); taa_comp && taa_comp->enabled)
    {
        params.fill_taa_params = [camera_ent](taa_pass::run_params& p) -> void
        {
            if(auto c = camera_ent.try_get<taa_component>())
            {
                p.config = c->settings;
            }
        };
        params.apply_taa_params = [camera_ent](camera& cam, const usize32_t& viewport_size) -> void
        {
            if(auto c = camera_ent.try_get<taa_component>())
            {
                const std::uint32_t sample_count = (std::min)(std::uint32_t(16),
                                                                (std::max)(std::uint32_t(2), c->settings.temporal_sample_count));
                cam.set_aa_data(viewport_size,
                                  static_cast<std::uint32_t>(gfx::get_render_frame()),
                                  sample_count,
                                  c->settings.jitter_amplitude);
            }
        };
    }

    if(auto fxaa_comp = camera_ent.try_get<fxaa_component>(); fxaa_comp && fxaa_comp->enabled && !params.fill_taa_params)
    {
        params.fill_fxaa_params = [camera_ent](fxaa_pass::run_params& params)
        {
            if(auto fxaa_comp = camera_ent.try_get<fxaa_component>())
            {
                // Fill FXAA parameters
            }
        };
    }
    
    if(auto ssr_comp = camera_ent.try_get<ssr_component>(); ssr_comp && ssr_comp->enabled)
    {
        params.fill_ssr_params = [camera_ent](ssr_pass::run_params& params)
        {
            if(auto ssr_comp = camera_ent.try_get<ssr_component>())
            {
                params.settings = ssr_comp->settings;
            }
        };
    }

    if(auto ssil_comp = camera_ent.try_get<ssil_component>(); ssil_comp && ssil_comp->enabled)
    {
        params.fill_ssil_params = [camera_ent](ssil_pass::run_params& params)
        {
            if(auto ssil_comp = camera_ent.try_get<ssil_component>())
            {
                params.settings = ssil_comp->settings;
            }
        };
    }

    if(auto gtao_comp = camera_ent.try_get<gtao_component>(); gtao_comp && gtao_comp->enabled)
    {
        params.fill_gtao_params = [camera_ent](gtao_pass::run_params& params)
        {
            if(auto gtao_comp = camera_ent.try_get<gtao_component>())
            {
                params.config = gtao_comp->settings;
            }
        };
    }

    if(auto gi_comp = camera_ent.try_get<gi_component>(); gi_comp && gi_comp->enabled)
    {
        params.fill_gi_params = [camera_ent](gi_settings& gi)
        {
            if(auto gi_comp = camera_ent.try_get<gi_component>())
            {
                gi = gi_comp->settings;
            }
        };
    }

    if(auto fog_comp = camera_ent.try_get<fog_component>(); fog_comp && fog_comp->enabled)
    {
        params.fill_fog_params = [camera_ent](fog_pass::run_params& params)
        {
            if(auto fog_comp = camera_ent.try_get<fog_component>())
            {
                params.config = fog_comp->settings;
            }
        };
    }

    return params;
}

auto pipeline::create_run_params(entt::handle camera_ent, scene* scn, const camera* cam) const -> rendering::pipeline::run_params
{
    auto params = create_run_params(camera_ent);
    if(!scn || !cam)
    {
        return params;
    }
    params.post_process_materials = resolve_post_process_materials(*scn, cam->get_position(), camera_ent);
    auto resolved = resolve_post_process_volumes(*scn, cam->get_position(), camera_ent);
    const bool has_any_volume = resolved.has_auto_exposure || resolved.has_bloom || resolved.has_tonemapping ||
                                resolved.has_fxaa || resolved.has_taa || resolved.has_ssr || resolved.has_assao || resolved.has_ssil || resolved.has_gtao ||
                                resolved.has_gi || resolved.has_fog;
    if(!has_any_volume)
    {
        return params;
    }
    if(resolved.has_auto_exposure)
    {
        auto_exposure_pass::settings s = resolved.auto_exposure;
        params.fill_auto_exposure_params = [s](auto_exposure_pass::run_params& p) { p.config = s; };
    }
    if(resolved.has_bloom)
    {
        bloom_pass::settings s = resolved.bloom;
        params.fill_bloom_params = [s](bloom_pass::run_params& p) { p.config = s; };
    }
    if(resolved.has_tonemapping)
    {
        tonemapping_pass::settings s = resolved.tonemapping;
        params.fill_hdr_params = [s](tonemapping_pass::run_params& p) { p.config = s; };
    }
    if(resolved.has_fxaa)
    {
        params.fill_fxaa_params = [](fxaa_pass::run_params&) {};
    }
    if(resolved.has_taa)
    {
        taa_pass::settings s = resolved.taa;
        params.fill_taa_params = [s](taa_pass::run_params& p) -> void { p.config = s; };
        params.apply_taa_params = [s](camera& cam, const usize32_t& viewport_size) -> void
        {
            const std::uint32_t sample_count =
                (std::min)(std::uint32_t(16), (std::max)(std::uint32_t(2), s.temporal_sample_count));
            cam.set_aa_data(viewport_size,
                              static_cast<std::uint32_t>(gfx::get_render_frame()),
                              sample_count,
                              s.jitter_amplitude);
        };
    }
    if(resolved.has_ssr)
    {
        params.weights.ssr = resolved.weights.ssr;
        ssr_pass::ssr_settings s = resolved.ssr;
        params.fill_ssr_params = [s](ssr_pass::run_params& p) { p.settings = s; };
    }
    if(resolved.has_assao)
    {
        assao_pass::settings s = resolved.assao;
        params.fill_assao_params = [s](assao_pass::run_params& p) { p.params = s; };
    }
    if(resolved.has_ssil)
    {
        params.weights.ssil = resolved.weights.ssil;
        ssil_pass::ssil_settings s = resolved.ssil;
        params.fill_ssil_params = [s](ssil_pass::run_params& p) { p.settings = s; };
    }
    if(resolved.has_gtao)
    {
        gtao_pass::settings s = resolved.gtao;
        params.fill_gtao_params = [s](gtao_pass::run_params& p) { p.config = s; };
    }
    if(resolved.has_gi)
    {
        params.weights.gi = resolved.weights.gi;
        gi_settings s = resolved.gi;
        params.fill_gi_params = [s](gi_settings& gi)
        {
            gi = s;
        };
    }
    if(resolved.has_fog)
    {
        fog_pass::settings s = resolved.fog;
        params.fill_fog_params = [s](fog_pass::run_params& p) { p.config = s; };
    }
    if(params.fill_taa_params)
    {
        params.fill_fxaa_params = {};
    }
    return params;
}

void pipeline::apply_feature_limits(run_params& params, const feature_limits& limits)
{
    if(!limits.post_process_materials)
    {
        params.post_process_materials.clear();
    }
    params.limits = limits;
    if(!limits.global_illumination)
    {
        params.fill_gi_params = {};
    }
    if(!limits.screen_space_reflections)
    {
        params.fill_ssr_params = {};
    }
    if(!limits.screen_space_indirect_lighting)
    {
        params.fill_ssil_params = {};
    }
    if(!limits.ambient_occlusion)
    {
        params.fill_gtao_params = {};
        params.fill_assao_params = {};
    }
    if(!limits.bloom)
    {
        params.fill_bloom_params = {};
    }
    if(limits.max_anti_aliasing != anti_aliasing_limit::temporal && params.fill_taa_params)
    {
        params.fill_taa_params = {};
        params.apply_taa_params = {};
        params.fill_fxaa_params = [](fxaa_pass::run_params&) {};
    }
    if(limits.max_anti_aliasing == anti_aliasing_limit::none)
    {
        params.fill_fxaa_params = {};
    }
}

void pipeline::apply_feature_support(run_params& params, const render_feature_support& support)
{
    const bool wants_gtao = static_cast<bool>(params.fill_gtao_params);
    if(!support.is_available(render_feature::gtao))
    {
        params.fill_gtao_params = {};
    }
    if(!support.is_available(render_feature::assao))
    {
        params.fill_assao_params = {};
    }
    else if(wants_gtao && !params.fill_gtao_params && !params.fill_assao_params)
    {
        params.fill_assao_params = [](assao_pass::run_params&) {};
    }
    if(!support.is_available(render_feature::auto_exposure))
    {
        params.fill_auto_exposure_params = {};
    }
    params.draws_clusters = params.draws_clusters && support.is_available(render_feature::cluster_rendering);
}

void pipeline::hand_view_over_to_gi(run_params& params)
{
    constexpr float hand_over_weight = 0.5f;
    const float gi_weight = params.weights.gi;
    if(!params.fill_gi_params || gi_weight >= 1.0f)
    {
        return;
    }
    if(gi_weight >= hand_over_weight)
    {
        params.weights.gi = (gi_weight - hand_over_weight) / (1.0f - hand_over_weight);
        return;
    }
    gi_settings gi;
    params.fill_gi_params(gi);
    const float remaining = 1.0f - gi_weight / hand_over_weight;
    params.weights.ssil *= remaining;
    if(gi.reflections.enabled)
    {
        params.weights.ssr *= remaining;
    }
    if(gi.ambient_occlusion.enabled)
    {
        params.weights.screen_ao *= remaining;
    }
    params.fill_gi_params = {};
}

void pipeline::apply_scene_light_finish(run_params& params)
{
    params.finishes_with_scene_light = true;
    params.force_hdr_buffers = true;
    // Without the tone curve's hook the run's pre-exposure is 1 (update_pre_exposure).
    params.fill_hdr_params = {};
    params.fill_auto_exposure_params = {};
    params.fill_bloom_params = {};
    params.fill_fxaa_params = {};
    params.post_process_materials.clear();
}

void pipeline::apply_transparent_background(run_params& params)
{
    params.transparent_background = true;
    // Black under the alpha: what the scene leaves empty adds nothing to what lies behind it.
    params.background_color = math::color::black();
    if(params.fill_fog_params)
    {
        params.fill_fog_params = [fill = std::move(params.fill_fog_params)](fog_pass::run_params& fog)
        {
            fill(fog);
            fog.config.sky_affect = 0.0f;
        };
    }
}

void pipeline::run_ui_pass(scene& scn,
                           const camera& camera,
                           const culling_view& culling,
                           gfx::render_view& rview,
                           const gfx::frame_buffer::ptr& output)
{
    APP_SCOPE_PERF("Rendering/3D Text Pass");

    // This pass draws into the final image after temporal AA has resolved the frame, so
    // nothing removes the subpixel jitter afterwards: a jittered projection would shift
    // every document and text by up to half a pixel each frame.
    const auto proj = camera.get_projection_unjittered();

    // Documents drawn straight into the output draw in views of their own: what follows them draws in
    // a view started after theirs, so the order stays far to near. Only something to draw starts one: an empty
    // view is still a render pass, which a tile-based GPU loads and stores for nothing.
    bgfx::ViewId ui_view_id = 0;
    bool has_ui_view = false;
    const auto get_ui_view = [&]() -> bgfx::ViewId
    {
        if(!has_ui_view)
        {
            gfx::render_pass pass("World UI/Elements Pass");
            pass.bind(output.get());
            // Offsets from the camera (camera::set_pass_view_proj): quads through vs_world_quad, text by its
            // transform's offset.
            camera.set_pass_view_proj(pass, proj);
            ui_view_id = pass.id;
            has_ui_view = true;
        }
        return ui_view_id;
    };

    struct world_space_ui_entry
    {
        entt::handle handle;
        ui_document_component* comp = nullptr;
        transform_component* transform_comp = nullptr;
        float distance = 0.0f;
    };
    struct world_space_ui_cache
    {
        std::vector<world_space_ui_entry> entries;
    };
    auto& ui_cache = cache_registry_.get_or_emplace<world_space_ui_cache>(cache_entity_);
    ui_cache.entries.clear();

    // World-space UI documents: draw quad with framebuffer texture
    if(world_quad_program_ && world_quad_program_->begin())
    {
        // Premultiplied blend: the document texture holds premultiplied alpha, and blending it
        // by source alpha again would darken every partly transparent pixel.
        constexpr uint64_t world_ui_state = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z |
                                            gfx::depth_test_nearer |
                                            BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA);

        scn.registry->view<transform_component, ui_document_component, active_component>().each(
            [&](auto e, auto&& transform_comp, auto&& ui_comp, auto&&)
            {
                if(ui_comp.render_mode != ui_render_mode::world_space)
                {
                    return;
                }
                if(!ui_comp.is_enabled() || !ui_comp.document || !ui_comp.document->IsVisible())
                {
                    return;
                }
                if(!ui_comp.draws_into_scene() && !ui_comp.framebuffer)
                {
                    return;
                }
                if(!is_on_rendered_layer(*scn.registry, e, culling.layers))
                {
                    return;
                }

                const auto& world_transform = transform_comp.get_transform_global();
                auto bbox = ui_comp.get_bounds();
                if(!culling.cam.test_obb(bbox, world_transform))
                {
                    return;
                }
                auto handle = scn.create_handle(e);
                float dist = math::distance2(camera.get_position(), world_transform.get_position());
                ui_cache.entries.push_back({handle, &ui_comp, &transform_comp, dist});
            });

        std::sort(ui_cache.entries.begin(), ui_cache.entries.end(), [](const world_space_ui_entry& a, const world_space_ui_entry& b)
        {
            return a.distance > b.distance;
        });

        auto& ui = engine::context().get_cached<ui_system>();
        // World to clip through the camera-relative view, the camera's position subtracted in double: a document's
        // large translation never meets the view's.
        const glm::dmat4 world_to_clip = glm::dmat4(proj.get_matrix() * camera.get_view_relative().get_matrix()) *
                                         glm::translate(glm::dmat4(1.0), -glm::dvec3(camera.get_position()));
        for(const auto& entry : ui_cache.entries)
        {
            auto& ui_comp = *entry.comp;
            auto handle = entry.handle;
            const auto& world_transform = entry.transform_comp->get_transform_global();
            if(ui_comp.draws_into_scene())
            {
                const glm::dmat4 document_to_world(ui_comp.get_document_to_world(world_transform));
                ui.render_world_space_into(ui_comp, output, math::mat4(world_to_clip * document_to_world));
                has_ui_view = false;
                continue;
            }
            const auto scale = ui_comp.get_world_space_scale();
            const auto model = world_transform * math::transform::scaling(scale);
            // Before the draw's state: starting a view submits it.
            const bgfx::ViewId quad_view = get_ui_view();
            auto topology = gfx::clip_quad(0.0f, 0.5f, 0.5f);
            bgfx::setState(topology | world_ui_state);
            world_quad_program_->set_texture(0, "s_tex", ui_comp.framebuffer.get(), 0);
            gfx::set_world_transform(model);
            bgfx::submit(quad_view, world_quad_program_->native_handle());
        }

        ui_cache.entries.clear();

        world_quad_program_->end();
    }

    
    struct world_space_text_entry
    {
        entt::handle handle;
        text_component* comp = nullptr;
        transform_component* transform_comp = nullptr;
        float distance = 0.0f;
    };
    struct world_space_text_cache
    {
        std::vector<world_space_text_entry> entries;
    };
    
    //this approach preserves the capacities of the vector
    auto& text_cache = cache_registry_.get_or_emplace<world_space_text_cache>(cache_entity_);
    text_cache.entries.clear();

    scn.registry->view<transform_component, text_component, active_component>().each(
        [&](auto e, auto&& transform_comp, auto&& text_comp, auto&& active)
        {
            if(!is_on_rendered_layer(*scn.registry, e, culling.layers))
            {
                return;
            }
            const auto& world_transform = transform_comp.get_transform_global();
            auto bbox = text_comp.get_bounds();

            if(!culling.cam.test_obb(bbox, world_transform))
            {
                return;
            }

            float dist = math::distance2(camera.get_position(), world_transform.get_position());
            auto handle = scn.create_handle(e);
            text_cache.entries.push_back({handle, &text_comp, &transform_comp, dist});
        });

    std::sort(text_cache.entries.begin(), text_cache.entries.end(), [](const world_space_text_entry& a, const world_space_text_entry& b)
    {
        return a.distance > b.distance;
    });

    for(const auto& entry : text_cache.entries)
    {
        auto& text_comp = *entry.comp;
        auto handle = entry.handle;
        // Placed as an offset from the camera, the view's origin.
        math::transform view_transform = entry.transform_comp->get_transform_global();
        view_transform.set_position(view_transform.get_position() - camera.get_position());
        text_comp.submit(get_ui_view(), view_transform, gfx::depth_test_nearer);
    }

    text_cache.entries.clear();

    bgfx::discard();
}


auto pipeline::is_on_rendered_layer(const entt::registry& registry, entt::entity entity, const layer_mask& render_mask)
    -> bool
{
    const auto* layer = registry.try_get<layer_component>(entity);
    return layer == nullptr || (layer->layers.mask & render_mask.mask) != 0;
}

auto pipeline::scene_sun::find_cascades() const -> const shadow::shadowmap_generator*
{
    return settings.shadow_params.type != sm_impl::esm ? component->find_shadow_map() : nullptr;
}

auto pipeline::find_scene_sun(scene& scn, const feature_limits& limits) -> hpp::optional<scene_sun>
{
    hpp::optional<scene_sun> sun;
    float strongest = -1.0f;
    scn.registry->view<transform_component, light_component, active_component>().each(
        [&](auto entity, auto&& transform_comp, auto&& light_comp, auto&& /*active*/)
        {
            if(!light_comp.is_enabled())
            {
                return;
            }
            const auto light = limit_light(light_comp.get_light(), limits);
            if(light.type != light_type::directional || light.intensity <= strongest)
            {
                return;
            }
            strongest = light.intensity;
            sun = scene_sun{entity, &light_comp, light, light_component::get_light_frame(transform_comp.get_transform_global())};
        });
    return sun;
}

auto pipeline::get_particle_screen_size(const camera& camera, const math::bbox& bounds, const math::vec3& eye) -> float
{
    return get_screen_size(camera, bounds, eye);
}

auto pipeline::run_particle_pass(scene& scn,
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
                                 const translucent_mesh_list* meshes,
                                 bool include_particles) -> gfx::texture::ptr
{
    APP_SCOPE_PERF("Rendering/Particle Pass");
    const bool has_meshes = meshes != nullptr && !meshes->is_empty() && meshes->draw;

    auto lbuffer_depth = rview.fbo_get("LBUFFER_DEPTH");
    gfx::texture::ptr reactive;
    reset_particle_stats(stats_);
    const auto overdraw_target = is_particle_overdraw_view_ && lbuffer_depth
                                     ? acquire_particle_overdraw_target(rview, lbuffer_depth)
                                     : gfx::frame_buffer::ptr{};
    const math::vec3 camera_velocity = get_camera_velocity(camera, dt);

    // Particles and see-through meshes draw with their own materials. Before the pass is set up there is neither.
    const bool is_set_up = particle_overdraw_program_ != nullptr;
    if(is_set_up)
    {
        // A program holds its shaders: the ones of materials no emitter draws any more, or that recompiled, go.
        particle_material_programs_.release_unused();
        const auto cam_pos = camera.get_position();
        particle_draw_keys particle_emitters = include_particles
                                                   ? gather_particle_emitters(scn, cam_pos, culling, dt, stats_)
                                                   : particle_draw_keys{};
        {
            APP_SCOPE_PERF("Rendering/Particle Pass/Sort Emitters");
            sort_particle_draw_keys(particle_emitters);
        }
        stats_.scene_collision_particles =
            collide_particles_with_scene(camera, rview, particle_emitters, particle_collision_scratch_);
        {
            APP_SCOPE_PERF("Rendering/Particle Pass/Submit Emitter Batches");
            const particle_batch_lists batches = build_particle_batches(particle_emitters, particle_handles_scratch_);
            const particle_batch_list& full_batches = batches.full;
            const particle_batch_list& half_batches = batches.half;
            const particle_batch_list& velocity_batches = batches.velocity;
            const bool has_lit_batches = batches.has_lit;
            // Soft particles fade against the scene's depth, and a material may read it (Depth Fade, Refraction).
            const bool wants_scene_depth =
                has_soft_particles(particle_emitters) || (batches.scene_textures & material_scene_texture_depth) != 0;
            // What the pass's meshes and particle materials read of the scene behind them.
            const uint32_t scene_reads = batches.scene_textures | (has_meshes ? meshes->scene_textures : 0u);
            if((!full_batches.empty() || !half_batches.empty() || has_meshes) && lbuffer_depth)
            {
                // The TAA lowers its history weight where particles cover the pixel (they have no motion
                // vectors). The coverage needs independent blend, and without a TAA reading it the particles
                // write the light buffer alone (a second target costs fill on every particle pixel).
                const bool has_reactive_target =
                    wants_reactive && get_render_feature_support().is_available(render_feature::particle_reactive_mask);
                const auto targets = has_reactive_target ? acquire_particle_targets(rview, lbuffer_depth) : lbuffer_depth;
                ps_soa::render_view_params params;
                params.has_reactive_target = has_reactive_target;
                forward_has_reactive_target_ = has_reactive_target;
                params.view_matrix = &camera.get_view()[0][0];
                params.eye = cam_pos;
                params.draw_distance_eye = culling.cam.get_position();
                params.camera_velocity = camera_velocity;
                params.forward = camera.get_view_inverse().z_unit_axis();
                const auto& planes = culling.cam.get_frustum().planes;
                for(size_t i = 0; i < planes.size(); ++i)
                {
                    params.frustum_planes[i] = planes[i].data;
                }
                // Half the view's height is 1 / projection[1][1] metres, at depth 1 through a perspective.
                params.pixels_per_metre = std::abs(camera.get_projection()[1][1]) * float(camera.get_viewport_size().height) * 0.5f;
                params.is_orthographic = camera.get_projection_mode() == projection_mode::orthographic;
                const auto pre_exposure_values = pre_exposure.to_uniform();
                params.pre_exposure = math::vec4(pre_exposure_values[0], pre_exposure_values[1], pre_exposure_values[2], pre_exposure_values[3]);
                params.pre_exposure_uniform = particle_pre_exposure_uniform_->native_handle();
                // Every particle draw reads the GPU's share of the pre-exposure from the environment SH at the lit
                // draws' sky stage (particle_shading.sh), so each draw binds it there.
                params.environment_texture = pre_exposure.gpu_texture;
                params.environment_sampler = particle_irradiance_sampler_->native_handle();
                params.environment_stage = k_particle_irradiance_stage;
                // Every draw sets the fog, also when it is off: uniform values outlive the draw that set them, so a
                // draw that left them would fog with whichever view set them last.
                params.bind_fog = [&](bool is_lit)
                {
                    fog_pass_.bind_uniforms(fog);
                    if(!is_lit)
                    {
                        fog_pass_.bind_particle_volume(k_particle_fog_volume_stage, fog);
                    }
                };
                // Lit batches and the translucent meshes read the scene's light, gathered once per view and bound before
                // each of their draws.
                const bool has_lit_particles = has_lit_batches;
                if(has_lit_particles || has_meshes)
                {
                    // What the run's own camera sees no light reaches that this camera does not see.
                    const auto* seen_in = &culling.cam == &camera ? nullptr : &culling.cam.get_frustum();
                    forward_lighting_ = std::make_shared<particle_scene_lighting>(
                        gather_particle_lighting(scn,
                                                 rview,
                                                 pre_exposure_values[0],
                                                 use_shadow_maps,
                                                 limits,
                                                 culling.cam.get_position(),
                                                 seen_in,
                                                 camera.get_position()));
                    forward_fog_ = &fog;
                    forward_pre_exposure_ = params.pre_exposure;
                    forward_environment_ = pre_exposure.gpu_texture;
                    forward_light_limit_ = uint32_t(std::clamp(limits.translucent_lights, 0, int(k_particle_max_lights)));
                    if(has_meshes && meshes->has_depth_prepass)
                    {
                        opaque_depth_before_translucency_ = depth_copy_pass_.run(rview,
                                                                                 {.name = "OPAQUE_DEPTH",
                                                                                  .source = lbuffer_depth->get_texture(1),
                                                                                  .pass_name = "Translucency/Opaque Depth Copy"});
                    }
                }
                if(has_lit_particles)
                {
                    params.bind_lighting = [&](const ps_soa::render_batch& batch)
                    {
                        return bind_particle_lighting(*forward_lighting_, batch);
                    };
                }
                if(scene_reads != 0)
                {
                    prepare_forward_scene_reads(rview, lbuffer_depth, hiz_depth, scene_reads, limits);
                }
                params.begin_material = [&](const ps_soa::render_batch& batch, const ps_soa::material_draw& draw)
                {
                    return begin_particle_material(batch, draw, camera);
                };
                const auto draw_batches = [&](bgfx::ViewId view, const particle_batch_list& batches)
                {
                    params.view = view;
                    const auto view_stats = ps_soa::render_view(params, batches.data(), uint32_t(batches.size()));
                    stats_.drawn_particles += view_stats.drawn_particles;
                    stats_.drawn_particles_batches += view_stats.draws;
                    stats_.drawn_particle_emitters += view_stats.drawn_emitters;
                    stats_.sorted_particle_keys += view_stats.sorted_keys;
                    return view_stats.draws > 0;
                };
                bool has_drawn = false;
                // The order-independent surfaces wait in their targets for their place among the sorted draws.
                bool is_composite_pending = false;
                if(has_meshes && meshes->has_order_independent)
                {
                    is_composite_pending = run_order_independent_pass(rview, camera, lbuffer_depth, *meshes);
                }
                if(!full_batches.empty() || has_meshes)
                {
                    params.scene_depth = !wants_scene_depth             ? bgfx::TextureHandle(BGFX_INVALID_HANDLE)
                                         : bgfx::isValid(forward_scene_depth_) ? forward_scene_depth_
                                                                               : resolve_particle_scene_depth(rview, hiz_depth, depth_copy_pass_);
                    gfx::render_pass pass("Translucency/Pass");
                    pass.bind(targets.get());
                    camera.set_pass_view_proj(pass, camera.get_projection());
                    // The meshes and the order-independent composite draw among the particle batches in one order:
                    // those that sort before a batch, before it.
                    size_t next_mesh = 0;
                    const auto draw_meshes_until = [&](const translucent_mesh_list::key* until)
                    {
                        while(true)
                        {
                            const bool has_mesh = has_meshes && next_mesh < meshes->keys.size();
                            if(!has_mesh && !is_composite_pending)
                            {
                                return;
                            }
                            const bool is_composite_next =
                                is_composite_pending &&
                                (!has_mesh || !is_drawn_before(meshes->keys[next_mesh], meshes->order_independent_key));
                            const auto& next = is_composite_next ? meshes->order_independent_key : meshes->keys[next_mesh];
                            if(until != nullptr && is_drawn_before(*until, next))
                            {
                                return;
                            }
                            if(is_composite_next)
                            {
                                submit_order_independent_composite(rview, pass.id, has_reactive_target);
                                is_composite_pending = false;
                            }
                            else
                            {
                                meshes->draw(pass.id, next_mesh);
                                ++next_mesh;
                            }
                            has_drawn = true;
                        }
                    };
                    if(has_meshes)
                    {
                        params.before_batch = [&](const ps_soa::render_batch& batch)
                        {
                            const translucent_mesh_list::key batch_key{batch.sort_priority, batch.distance};
                            draw_meshes_until(&batch_key);
                        };
                    }
                    if(!full_batches.empty())
                    {
                        has_drawn = draw_batches(pass.id, full_batches) || has_drawn;
                    }
                    draw_meshes_until(nullptr);
                    params.before_batch = nullptr;
                }
                if(!half_batches.empty())
                {
                    // The half-size targets do not attach the scene depth: soft particles read it as it is.
                    const auto& scene_depth = hiz_depth ? hiz_depth : lbuffer_depth->get_texture(1);
                    params.scene_depth = wants_scene_depth ? scene_depth->native_handle()
                                                           : bgfx::TextureHandle(BGFX_INVALID_HANDLE);
                    params.is_transmittance_target = true;
                    particle_half_res_pass::run_params half_params;
                    half_params.cam = &camera;
                    half_params.lbuffer_depth = lbuffer_depth;
                    half_params.reactive = has_reactive_target ? targets->get_texture(1) : gfx::texture::ptr{};
                    half_params.has_independent_blend = has_reactive_target;
                    half_params.draw_particles = [&](bgfx::ViewId view) { return draw_batches(view, half_batches); };
                    has_drawn = particle_half_res_pass_.run(rview, half_params) || has_drawn;
                }
                if(has_reactive_target && has_drawn)
                {
                    reactive = targets->get_texture(1);
                }
                params.bind_lighting = nullptr;
                forward_lighting_.reset();
                forward_light_pick_ = {};
                forward_fog_ = nullptr;
                forward_scene_color_ = BGFX_INVALID_HANDLE;
                forward_scene_depth_ = BGFX_INVALID_HANDLE;
                forward_scene_blurred_ = BGFX_INVALID_HANDLE;
                const auto& velocity_target = rview.fbo_find("VELOCITY_FBO");
                if(has_meshes && meshes->draw_velocity && velocity_target)
                {
                    // Surfaces that Write Velocity replace the scene's motion behind them with their own.
                    gfx::render_pass pass("Translucency/Velocity");
                    pass.bind(velocity_target.get());
                    camera.set_pass_view_proj(pass, camera.get_projection());
                    meshes->draw_velocity(pass.id);
                }
                if(!velocity_batches.empty() && velocity_target)
                {
                    // Nearly opaque particles replace the scene's motion vectors with their own, so the TAA
                    // reprojects them (rasterized jittered like the scene's movers, previous frame unjittered).
                    gfx::render_pass pass("Particles/Velocity");
                    pass.bind(velocity_target.get());
                    camera.set_pass_view_proj(pass, camera.get_projection());
                    // For offsets from the camera, the view's origin (camera::set_pass_view_proj).
                    const math::transform prev_view_proj(camera.get_prev_view_projection_from_current_unjittered());
                    params.view = pass.id;
                    params.scene_depth = BGFX_INVALID_HANDLE;
                    params.is_transmittance_target = false;
                    params.has_reactive_target = false;
                    params.prev_view_proj = &prev_view_proj.get_matrix()[0][0];
                    params.prev_view_proj_uniform = particle_prev_view_proj_uniform_->native_handle();
                    const auto view_stats =
                        ps_soa::render_view(params, velocity_batches.data(), uint32_t(velocity_batches.size()));
                    stats_.drawn_particles_batches += view_stats.draws;
                    stats_.sorted_particle_keys += view_stats.sorted_keys;
                }
                if(overdraw_target && particle_overdraw_program_->begin())
                {
                    // Every draw of the pass again, counting the fragments it rasterizes: half-resolution ones
                    // shade a quarter of the pixels they cover, the velocity draws as many again. Each list
                    // gets its own view: a view runs all its culling dispatches before any of its draws.
                    constexpr float half_resolution_weight = 0.25f;
                    params.overdraw_program = particle_overdraw_program_->native_handle();
                    params.scene_depth = BGFX_INVALID_HANDLE;
                    params.is_transmittance_target = false;
                    params.has_reactive_target = false;
                    params.prev_view_proj = nullptr;
                    const auto count_batches = [&](const particle_batch_list& batches, float weight)
                    {
                        if(batches.empty())
                        {
                            return;
                        }
                        gfx::render_pass pass("Particles/Overdraw");
                        pass.bind(overdraw_target.get());
                        camera.set_pass_view_proj(pass, camera.get_projection());
                        params.view = pass.id;
                        params.overdraw_weight = weight;
                        ps_soa::render_view(params, batches.data(), uint32_t(batches.size()));
                    };
                    count_batches(full_batches, 1.0f);
                    count_batches(half_batches, half_resolution_weight);
                    if(velocity_target)
                    {
                        count_batches(velocity_batches, 1.0f);
                    }
                    params.overdraw_weight = 0.0f;
                    particle_overdraw_program_->end();
                }
            }
        }
    }
    return reactive;
}

void pipeline::prepare_forward_scene_reads(gfx::render_view& rview,
                                           const gfx::frame_buffer::ptr& lbuffer_depth,
                                           const gfx::texture::ptr& hiz_depth,
                                           uint32_t scene_textures,
                                           const feature_limits& limits)
{
    forward_scene_color_ = BGFX_INVALID_HANDLE;
    forward_scene_depth_ = BGFX_INVALID_HANDLE;
    forward_scene_blurred_ = BGFX_INVALID_HANDLE;
    if((scene_textures & material_scene_texture_depth) != 0)
    {
        forward_scene_depth_ = resolve_particle_scene_depth(rview, hiz_depth, depth_copy_pass_);
    }
    const auto& lbuffer = rview.fbo_find("LBUFFER");
    if((scene_textures & material_scene_texture_color) == 0 || !limits.translucent_scene_color || !lbuffer)
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Translucency/Scene Color Copy");
    const auto& source = lbuffer->get_texture(0);
    const auto& copy = rview.tex_acquire_transient("TRANSLUCENT_SCENE_COLOR",
                                                   {.size = lbuffer_depth->get_size(),
                                                    .format = source->info.format,
                                                    .flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_UVW_CLAMP});
    const auto& fbo = rview.fbo_acquire_transient("TRANSLUCENT_SCENE_COLOR", {copy});
    blit_pass_.run(rview, {.input = source, .output = fbo});
    forward_scene_color_ = copy->native_handle();
    if((scene_textures & material_scene_texture_blurred_color) != 0 && scene_downsample_program_)
    {
        APP_SCOPE_PERF("Rendering/Translucency/Scene Color Blur");
        // Without the program there is no blurred copy: rough surfaces then read the sharp one (bind_forward_lighting).
        const auto half = downsample_scene_copy(rview, copy, "TRANSLUCENT_SCENE_HALF");
        const auto quarter = half ? downsample_scene_copy(rview, half, "TRANSLUCENT_SCENE_BLURRED") : nullptr;
        forward_scene_blurred_ = quarter ? quarter->native_handle() : bgfx::TextureHandle(BGFX_INVALID_HANDLE);
    }
}

auto pipeline::downsample_scene_copy(gfx::render_view& rview, const gfx::texture::ptr& source, const std::string& name)
    -> gfx::texture::ptr
{
    const auto source_size = source->get_size();
    const usize32_t size{std::max(source_size.width / 2u, 1u), std::max(source_size.height / 2u, 1u)};
    const auto& half = rview.tex_acquire_transient(
        name,
        {.size = size, .format = source->info.format, .flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_UVW_CLAMP});
    const auto& fbo = rview.fbo_acquire_transient(name, {half});
    if(!scene_downsample_program_->begin())
    {
        return nullptr;
    }
    gfx::render_pass pass("Translucency/Scene Color Blur");
    pass.bind(fbo.get());
    pass.set_view_proj({}, {});
    gfx::set_texture(scene_downsample_sampler_, 0, source);
    gfx::set_uniform(scene_downsample_params_,
                     math::vec4(1.0f / float(source_size.width), 1.0f / float(source_size.height), 0.0f, 0.0f));
    bgfx::setState(gfx::clip_quad(1.0f) | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
    bgfx::submit(pass.id, scene_downsample_program_->native_handle());
    scene_downsample_program_->end();
    return half;
}

auto pipeline::run_order_independent_pass(gfx::render_view& rview,
                                          const camera& camera,
                                          const gfx::frame_buffer::ptr& lbuffer_depth,
                                          const translucent_mesh_list& meshes) -> bool
{
    if(!oit_composite_program_ || !oit_composite_program_->is_valid() || !meshes.draw_order_independent)
    {
        return false;
    }
    APP_SCOPE_PERF("Rendering/Translucency/Order Independent");
    const auto size = lbuffer_depth->get_size();
    const uint64_t target_flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP;
    const auto& accum =
        rview.tex_acquire_transient("OIT_ACCUM", {.size = size, .format = bgfx::TextureFormat::RGBA16F, .flags = target_flags});
    const auto& weight =
        rview.tex_acquire_transient("OIT_WEIGHT", {.size = size, .format = bgfx::TextureFormat::R16F, .flags = target_flags});
    const auto& depth = lbuffer_depth->get_texture(1);
    const auto& fbo = rview.fbo_acquire_transient("OIT", {accum, weight, depth});
    {
        // The light sums start at 0 and what the layers let through at 1; the weights' target clears to 0 with them.
        gfx::render_pass pass("Translucency/Order Independent");
        pass.clear(BGFX_CLEAR_COLOR, 0x000000ff, 1.0f, 0);
        pass.bind(fbo.get());
        camera.set_pass_view_proj(pass, camera.get_projection());
        meshes.draw_order_independent(pass.id);
    }
    return true;
}

void pipeline::submit_order_independent_composite(gfx::render_view& rview, bgfx::ViewId view, bool has_reactive_target)
{
    const auto& accum = rview.tex_find("OIT_ACCUM");
    const auto& weight = rview.tex_find("OIT_WEIGHT");
    if(!accum || !weight || !oit_composite_program_->begin())
    {
        return;
    }
    gfx::set_texture(oit_accum_sampler_, 0, accum);
    gfx::set_texture(oit_weight_sampler_, 1, weight);
    gfx::set_uniform(oit_params_uniform_, math::vec4(MATERIAL_DEFAULT_TAA_RESPONSE, 0.0f, 0.0f, 0.0f));
    // The scene's alpha stays: the composite covers its colour only.
    const uint64_t blend = BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_SRC_ALPHA,
                                                          BGFX_STATE_BLEND_INV_SRC_ALPHA,
                                                          BGFX_STATE_BLEND_ZERO,
                                                          BGFX_STATE_BLEND_ONE);
    bgfx::setState(gfx::clip_quad(1.0f) | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | blend |
                       (has_reactive_target ? BGFX_STATE_BLEND_INDEPENDENT : 0),
                   has_reactive_target ? ps_soa::reactive_blend_rgba : 0u);
    bgfx::submit(view, oit_composite_program_->native_handle());
    oit_composite_program_->end();
}

auto is_drawn_before(const translucent_mesh_list::key& a, const translucent_mesh_list::key& b) -> bool
{
    if(a.sort_priority != b.sort_priority)
    {
        return a.sort_priority < b.sort_priority;
    }
    return a.distance > b.distance;
}

void pipeline::bind_forward_lighting(const math::bbox& bounds,
                                     bool is_lit,
                                     const forward_probe& probe,
                                     uint32_t scene_textures,
                                     bool uses_gi,
                                     bool uses_gi_reflections)
{
    if(uses_gi && forward_gi_cache_ != nullptr)
    {
        forward_gi_cache_->bind_for_surfaces(MATERIAL_FORWARD_GI_INDIRECTION_STAGE, MATERIAL_FORWARD_GI_SH_STAGE);
        const bool has_traced = uses_gi_reflections && forward_gi_reflection_ != nullptr;
        gfx::set_uniform(forward_gi_uniform_,
                         math::vec4(forward_gi_intensity_, forward_gi_max_roughness_, forward_gi_roughness_fade_scale_, has_traced ? 1.0f : 0.0f));
        gfx::set_uniform(forward_gi_region_uniform_,
                         math::vec4(float(forward_gi_reflection_min_.x),
                                    float(forward_gi_reflection_min_.y),
                                    float(forward_gi_reflection_max_.x),
                                    float(forward_gi_reflection_max_.y)));
    }
    if(scene_textures != 0)
    {
        // Without a copy the colour reads black (the zero SH stands in) and the shader leaves its refraction off.
        const auto stages = get_forward_scene_texture_stages(is_lit, scene_textures, uses_gi);
        const bool has_color = bgfx::isValid(forward_scene_color_);
        if((scene_textures & material_scene_texture_color) != 0)
        {
            bgfx::setTexture(stages.color,
                             forward_scene_color_sampler_->native_handle(),
                             has_color ? forward_scene_color_ : particle_no_sky_->native_handle());
        }
        if((scene_textures & material_scene_texture_depth) != 0)
        {
            bgfx::setTexture(stages.depth,
                             forward_scene_depth_sampler_->native_handle(),
                             bgfx::isValid(forward_scene_depth_)
                                 ? forward_scene_depth_
                                 : default_textures::get().camera_far_depth_texture()->native_handle());
        }
        if((scene_textures & material_scene_texture_blurred_color) != 0)
        {
            // Without a blurred copy a rough surface reads the sharp one: it refracts unblurred, not black.
            const bgfx::TextureHandle sharp = has_color ? forward_scene_color_ : particle_no_sky_->native_handle();
            bgfx::setTexture(stages.blurred_color,
                             forward_scene_blurred_sampler_->native_handle(),
                             bgfx::isValid(forward_scene_blurred_) ? forward_scene_blurred_ : sharp);
        }
        gfx::set_uniform(forward_scene_uniform_, math::vec4(has_color ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f));
    }
    const particle_scene_lighting* lighting = forward_lighting_.get();
    // The sky's SH, whose texel 9 holds the GPU's share of the pre-exposure; without a sky the pre-exposure's own
    // texture, which holds the share at the same texel.
    bgfx::TextureHandle sky = forward_environment_;
    if(lighting != nullptr && bgfx::isValid(lighting->irradiance))
    {
        sky = lighting->irradiance;
    }
    if(!bgfx::isValid(sky))
    {
        sky = particle_no_sky_->native_handle();
    }
    bgfx::setTexture(k_forward_irradiance_stage, forward_irradiance_sampler_->native_handle(), sky);
    gfx::set_uniform(particle_pre_exposure_uniform_, forward_pre_exposure_);
    const uint8_t fog_stage = is_lit ? k_forward_lit_fog_volume_stage : k_forward_unlit_fog_volume_stage;
    if(forward_fog_ != nullptr)
    {
        // Every draw sets the fog, also when it is off: uniform values outlive the draw that set them.
        fog_pass_.bind_uniforms(*forward_fog_);
        fog_pass_.bind_volume(fog_stage, forward_fog_volume_sampler_->native_handle(), *forward_fog_);
    }
    if(!is_lit)
    {
        return;
    }
    auto& pick = forward_light_pick_;
    const bool is_picked = pick.lighting == lighting && pick.bounds.min == bounds.min && pick.bounds.max == bounds.max;
    if(!is_picked)
    {
        pick.lighting = lighting;
        pick.bounds = bounds;
        std::array<size_t, k_particle_max_lights> picked{};
        pick.count = lighting != nullptr ? std::min(pick_particle_lights(*lighting, bounds, pick.lights, &picked), forward_light_limit_) : 0u;
        pack_forward_light_shadows(lighting, picked.data(), pick.count);
        // Uniform values outlive the draws that set them: the model's other submeshes keep these.
        gfx::set_uniform(forward_lights_uniform_, pick.lights.data(), uint16_t(k_particle_light_vec4s));
        gfx::set_uniform(forward_light_shadows_uniform_, pick.shadows.data(), uint16_t(pick.shadows.size()));
    }
    const uint32_t light_count = pick.count;
    bind_forward_light_shadow_atlas();
    const bool has_probe = probe.type != forward_probe::kind::none && bgfx::isValid(probe.cubemap);
    const math::vec4 lighting_params(float(light_count),
                                     has_probe ? float(probe.type) : 0.0f,
                                     lighting != nullptr ? lighting->get_sun_shadow_strength() : 1.0f,
                                     0.0f);
    gfx::set_uniform(forward_sun_direction_uniform_, lighting != nullptr ? lighting->sun_direction : math::vec4(0.0f, -1.0f, 0.0f, 0.0f));
    gfx::set_uniform(forward_sun_color_uniform_, lighting != nullptr ? lighting->sun_color : math::vec4(0.0f));
    gfx::set_uniform(forward_lighting_uniform_, lighting_params);
    if(uses_gi_reflections)
    {
        // Without a trace this frame the stand-in keeps the sampler bound; u_fwd_gi.w says it holds nothing.
        const bgfx::TextureHandle traced = forward_gi_reflection_ ? forward_gi_reflection_->native_handle() : particle_no_shadow_->native_handle();
        bgfx::setTexture(k_forward_probe_stage, forward_gi_reflection_sampler_->native_handle(), traced, BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP);
    }
    else
    {
        bgfx::setTexture(k_forward_probe_stage,
                         forward_probe_sampler_->native_handle(),
                         has_probe ? probe.cubemap : forward_no_probe_->native_handle());
    }
    gfx::set_uniform(forward_probe_uniform_, probe.data.data(), k_forward_probe_vec4s);
    gfx::set_uniform(forward_probe_inv_world_uniform_, probe.inv_world);
    if(lighting != nullptr && lighting->shadow != nullptr)
    {
        lighting->shadow->submit_uniforms(k_forward_shadow_stage, shadow::shadowmap_generator::no_compare_stage, lighting->origin);
        return;
    }
    bind_no_sun_shadow(k_forward_shadow_stage);
}

void pipeline::bind_no_sun_shadow(uint8_t stage)
{
    const auto& samplers = shadow_resources_->get_uniforms().s_shadow_maps;
    for(size_t i = 0; i < samplers.size(); ++i)
    {
        bgfx::setTexture(uint8_t(stage + i), samplers[i]->native_handle(), particle_no_shadow_->native_handle());
    }
}

void pipeline::bind_forward_gi_layer(uint32_t scene_textures, const gfx::texture::ptr& opaque_depth, const math::vec4& layer_target)
{
    gfx::set_texture(forward_gi_layer_depth_sampler_,
                     MATERIAL_FORWARD_GI_INDIRECTION_STAGE,
                     opaque_depth,
                     BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP);
    gfx::set_uniform(forward_gi_layer_uniform_, layer_target);
    if(scene_textures == 0)
    {
        return;
    }
    // The layer is drawn before the lighting: no scene colour exists yet, and only the normal, metallic and roughness
    // the graph computes are kept.
    const auto stages = get_forward_scene_texture_stages(true, scene_textures, true);
    if((scene_textures & material_scene_texture_color) != 0)
    {
        bgfx::setTexture(stages.color, forward_scene_color_sampler_->native_handle(), particle_no_sky_->native_handle());
    }
    if((scene_textures & material_scene_texture_depth) != 0)
    {
        gfx::set_texture(forward_scene_depth_sampler_, stages.depth, opaque_depth);
    }
    if((scene_textures & material_scene_texture_blurred_color) != 0)
    {
        bgfx::setTexture(stages.blurred_color, forward_scene_blurred_sampler_->native_handle(), particle_no_sky_->native_handle());
    }
    gfx::set_uniform(forward_scene_uniform_, math::vec4(0.0f));
}

void pipeline::pack_forward_light_shadows(const particle_scene_lighting* lighting, const size_t* picked, uint32_t light_count)
{
    auto& pick = forward_light_pick_;
    pick.shadows.fill(math::vec4(0.0f));
    pick.has_shadow = false;
    for(uint32_t i = 0; i < light_count; ++i)
    {
        const auto& light = lighting->lights[picked[i]];
        fog_pass::pack_light_shadow(light.shadow,
                                    light.is_spot,
                                    pick.shadows.data() + i * fog_pass::light_shadow_vec4s,
                                    lighting->origin);
        pick.has_shadow = pick.has_shadow || light.shadow != nullptr;
    }
}

void pipeline::bind_forward_light_shadow_atlas()
{
    const auto& pick = forward_light_pick_;
    // A stand-in keeps the sampler bound while no light of the draw has a map: every record then says unshadowed.
    const auto atlas = shadow::shadow_atlas::get().get_color_texture();
    if(pick.has_shadow && bgfx::isValid(atlas))
    {
        bgfx::setTexture(k_forward_light_shadow_stage,
                         forward_light_shadow_atlas_sampler_->native_handle(),
                         atlas,
                         BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP);
        return;
    }
    bgfx::setTexture(k_forward_light_shadow_stage, forward_light_shadow_atlas_sampler_->native_handle(), particle_no_shadow_->native_handle());
}

auto pipeline::can_light_particles_with_gi(const particle_emitter_component& emitter) -> bool
{
    const bool asks = emitter.get_ambient_light() == ps_soa::particle_ambient::global_illumination &&
                      emitter.get_render_mode() != ps_soa::render_mode::mesh;
    if(!asks)
    {
        return false;
    }
    // A material that has not loaded, or that the scene does not light, draws unlit.
    const graph_material* material = emitter.get_particle_material();
    if(get_particle_draw_lighting(emitter, material) == ps_soa::particle_lighting::unlit)
    {
        return false;
    }
    return fits_material_graph_particle_gi(uint32_t(material->get_textures().size()), material->get_scene_textures()) &&
           ps_soa::get_particle_data_storage() == shader_buffer_storage::buffer;
}

void pipeline::collect_particle_gi_emitters(scene& scn,
                                            const culling_view& culling,
                                            delta_t dt,
                                            std::vector<particle_gi_emitter>& emitters)
{
    emitters.clear();
    const float camera_speed = math::length(get_camera_velocity(culling.cam, dt));
    const ps_soa::particle_quality& quality = ps_soa::get_quality();
    scn.registry->view<transform_component, particle_emitter_component, active_component>().each(
        [&](auto e, auto&& /*transform_comp*/, auto&& emitter, auto&& /*active*/)
        {
            if(!emitter.is_enabled() || !is_on_rendered_layer(*scn.registry, e, culling.layers) || !can_light_particles_with_gi(emitter))
            {
                return;
            }
            const auto handle = emitter.get_emitter_handle();
            if(!ps_soa::is_valid(handle) || emitter.get_num_particles() == 0)
            {
                return;
            }
            // The emitters the particle pass draws (gather_particle_emitters), before its particle budget: one the
            // budget leaves out this frame keeps its probes for the frame it fits again.
            if(!view_particle_emitter(emitter, culling.cam, camera_speed, quality).is_drawn)
            {
                return;
            }
            // A particle is lit where its centre is: the box without the size of its quad.
            math::bbox lit_bounds;
            ps_soa::get_lit_aabb(handle, lit_bounds);
            if(is_finite(lit_bounds))
            {
                emitters.push_back({handle, lit_bounds});
            }
        });
}

void pipeline::set_particle_gi_emitters(const std::vector<ps_soa::emitter_handle>& emitters)
{
    particle_gi_emitters_.clear();
    for(const auto& emitter : emitters)
    {
        particle_gi_emitters_.push_back(emitter.idx);
    }
    std::sort(particle_gi_emitters_.begin(), particle_gi_emitters_.end());
}

auto pipeline::draws_particles_with_gi(const ps_soa::render_batch& batch) const -> bool
{
    // A lit emitter draws on its own (is_same_particle_batch), so the batch is the emitter.
    if(forward_gi_cache_ == nullptr || !forward_gi_cache_->has_surface_sh() || batch.count != 1)
    {
        return false;
    }
    return std::binary_search(particle_gi_emitters_.begin(), particle_gi_emitters_.end(), batch.emitters[0].idx);
}

auto pipeline::bind_particle_lighting(const particle_scene_lighting& lighting, const ps_soa::render_batch& batch) -> bool
{
    const bool reads_gi = draws_particles_with_gi(batch);
    if(reads_gi)
    {
        const particle_gi_stages stages = get_material_graph_particle_gi_stages();
        forward_gi_cache_->bind_for_surfaces(stages.indirection, stages.sh);
        gfx::set_uniform(forward_gi_uniform_, math::vec4(forward_gi_intensity_, 0.0f, 0.0f, 0.0f));
    }
    math::bbox bounds;
    for(uint32_t e = 0; e < batch.count; ++e)
    {
        math::bbox emitter_bounds;
        ps_soa::get_aabb(batch.emitters[e], emitter_bounds);
        if(e == 0)
        {
            bounds = emitter_bounds;
        }
        else
        {
            bounds.add_point(emitter_bounds.min);
            bounds.add_point(emitter_bounds.max);
        }
    }
    std::array<math::vec4, k_particle_light_vec4s> lights{};
    const uint32_t light_count = pick_particle_lights(lighting, bounds, lights);
    const float lighting_params[4] = {float(light_count),
                                      lighting.pre_exposure,
                                      lighting.get_sun_shadow_strength(),
                                      0.0f};
    gfx::set_uniform(particle_sun_direction_uniform_, lighting.sun_direction);
    gfx::set_uniform(particle_sun_color_uniform_, lighting.sun_color);
    gfx::set_uniform(particle_lighting_uniform_, lighting_params);
    gfx::set_uniform(particle_lights_uniform_, lights.data(), uint16_t(k_particle_light_vec4s));
    const bgfx::TextureHandle sky = bgfx::isValid(lighting.irradiance) ? lighting.irradiance : particle_no_sky_->native_handle();
    bgfx::setTexture(k_particle_irradiance_stage, particle_irradiance_sampler_->native_handle(), sky);
    if(lighting.shadow)
    {
        lighting.shadow->submit_uniforms(k_particle_shadow_stage, shadow::shadowmap_generator::no_compare_stage, lighting.origin);
        return reads_gi;
    }
    bind_no_sun_shadow(k_particle_shadow_stage);
    return reads_gi;
}

void pipeline::copy_to_render_texture(gfx::render_view& rview,
                                      const gfx::frame_buffer::ptr& image,
                                      const gfx::frame_buffer::ptr& target)
{
    if(!image || !target)
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Render Texture Copy");
    blit_pass_.run(rview, {.input = image->get_texture(), .output = target, .decode_srgb = true});
}

void pipeline::copy_to_screen(gfx::render_view& rview,
                              const gfx::frame_buffer::ptr& image,
                              const gfx::frame_buffer::ptr& screen,
                              const urect32_t& rect,
                              bool blends)
{
    if(!image || !screen)
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Screen Copy");
    blit_pass_.run(rview,
                   {.input = image->get_texture(),
                    .output = screen,
                    .alpha = blends ? blit_pass::alpha_mode::premultiplied_over : blit_pass::alpha_mode::copy,
                    .output_rect = rect});
}

auto pipeline::get_material_clip_planes(const camera& view_camera) -> math::vec4
{
    constexpr float taa_mip_bias = -0.3f;
    return {view_camera.get_near_clip(), view_camera.get_far_clip(), view_camera.is_jittered() ? taa_mip_bias : 0.0f, 0.0f};
}

auto pipeline::begin_particle_material(const ps_soa::render_batch& batch, const ps_soa::material_draw& draw, const camera& view_camera)
    -> bgfx::ProgramHandle
{
    constexpr size_t unlit_variant = 0;
    constexpr size_t lit_variant = 1;
    constexpr size_t velocity_variant = 2;
    constexpr size_t lit_gi_variant = 3;
    const graph_material& material = *batch.material;
    const size_t color_variant = !draw.is_lit ? unlit_variant : draw.reads_gi ? lit_gi_variant : lit_variant;
    const std::string& vertex_variant = particle_material_variants_[draw.is_velocity ? velocity_variant : color_variant];
    // A material that is lit has a variant of its own for the emitters whose Lighting is Unlit.
    static const std::string lit_fragment_variant = "particle";
    static const std::string unlit_fragment_variant = "particle_unlit";
    static const std::string velocity_fragment_variant = "particle_velocity";
    const bool is_lit_material = material.get_shading_model() != material_shading_model::unlit;
    const std::string& fragment_variant = draw.is_velocity                  ? velocity_fragment_variant
                                          : is_lit_material && !draw.is_lit ? unlit_fragment_variant
                                                                            : lit_fragment_variant;
    gpu_program* program = particle_material_programs_.begin(material, vertex_variant, fragment_variant);
    const bool is_lit_by_gi = program != nullptr && color_variant == lit_gi_variant && !draw.is_velocity;
    if(program == nullptr && draw.reads_gi)
    {
        // A particle vertex shader without the variant the GI lights draws the emitter with the sky's light: the
        // radiance cache's buffers stay bound and no program reads them.
        program = particle_material_programs_.begin(material, particle_material_variants_[lit_variant], fragment_variant);
    }
    if(program == nullptr)
    {
        return BGFX_INVALID_HANDLE;
    }
    stats_.gi_lit_particle_emitters += is_lit_by_gi ? 1u : 0u;
    particle_material_programs_.submit_particle_values(material, draw.address_mask, draw.address_flags);
    particle_material_programs_.submit_camera_position(view_camera.get_position());
    gfx::set_uniform(particle_clip_planes_uniform_, get_material_clip_planes(view_camera));
    if((material.get_scene_textures() & material_scene_texture_color) != 0)
    {
        // The copy of the lit scene the pass took for what reads it; without one the material reads black.
        const bool has_scene = bgfx::isValid(forward_scene_color_);
        bgfx::setTexture(get_material_graph_particle_scene_color_stage(material.get_shading_model()),
                         particle_scene_color_sampler_->native_handle(),
                         has_scene ? forward_scene_color_ : particle_no_sky_->native_handle(),
                         BGFX_SAMPLER_UVW_CLAMP);
        gfx::set_uniform(particle_scene_uniform_, math::vec4(has_scene ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f));
    }
    return program->native_handle();
}

void pipeline::request_gpu_counts()
{
    gpu_counts_.request_readback();
    stats_.gpu_counts.reset();
}

// pipeline_stats implementation
namespace
{
/// The last render frame pipeline_stats::request_view_counts asked counts for; 0 before the first call.
std::atomic<uint32_t> view_counts_requested_until{0};
} // namespace

void pipeline_stats::request_view_counts(uint32_t frames)
{
    // A longer request made by someone else stays.
    const uint32_t until = gfx::get_render_frame() + frames;
    const uint32_t current = view_counts_requested_until.load(std::memory_order_relaxed);
    view_counts_requested_until.store((std::max)(until, current), std::memory_order_relaxed);
}

auto pipeline_stats::are_view_counts_requested() -> bool
{
    const uint32_t until = view_counts_requested_until.load(std::memory_order_relaxed);
    return until != 0 && gfx::get_render_frame() <= until;
}

void pipeline_stats::add_batch_stats(const batch_stats& stats)
{
    batching_stats.total_batches += stats.total_batches;
    batching_stats.total_instances += stats.total_instances;
    batching_stats.collection_time_ms += stats.collection_time_ms;
    batching_stats.preparation_time_ms += stats.preparation_time_ms;
    batching_stats.submission_time_ms += stats.submission_time_ms;
    batching_stats.instance_buffer_memory_used += stats.instance_buffer_memory_used;
    batching_stats.split_batches += stats.split_batches;
    
    // Recalculate derived stats
    batching_stats.calculate_derived_stats();
}

auto pipeline_stats::has_gpu_draws(gpu_count_source source) const -> bool
{
    switch(source)
    {
        case gpu_count_source::clusters:
            return clusters.submeshes > 0;
        case gpu_count_source::shadow_clusters:
            return shadow_clusters.submeshes > 0;
        case gpu_count_source::plants:
            return has_gpu_foliage;
        default:
            return false;
    }
}

auto pipeline_stats::has_gpu_draws() const -> bool
{
    for(size_t i = 0; i < size_t(gpu_count_source::count); ++i)
    {
        if(has_gpu_draws(gpu_count_source(i)))
        {
            return true;
        }
    }
    return false;
}

void pipeline_stats::add_stats(const pipeline_stats& stats)
{
    drawn_models += stats.drawn_models;
    drawn_static_submeshes += stats.drawn_static_submeshes;
    drawn_skinned_models += stats.drawn_skinned_models;
    drawn_skinned_submeshes += stats.drawn_skinned_submeshes;
    drawn_submeshes_for_shadows += stats.drawn_submeshes_for_shadows;
    drawn_skinned_submeshes_for_shadows += stats.drawn_skinned_submeshes_for_shadows;
    visible_models += stats.visible_models;
    culled_models += stats.culled_models;
    visible_submeshes += stats.visible_submeshes;
    culled_submeshes += stats.culled_submeshes;
    drawn_shadow_casters += stats.drawn_shadow_casters;
    culled_shadow_casters += stats.culled_shadow_casters;
    drawn_lights += stats.drawn_lights;
    culled_lights += stats.culled_lights;
    drawn_lights_casting_shadows += stats.drawn_lights_casting_shadows;
    shadow_maps_rendered += stats.shadow_maps_rendered;
    shadow_maps_reused += stats.shadow_maps_reused;
    shadow_maps_restored += stats.shadow_maps_restored;
    gi_cards += stats.gi_cards;
    gi_captures += stats.gi_captures;
    gi_material_changes += stats.gi_material_changes;
    gi_direct_dirty_pages += stats.gi_direct_dirty_pages;
    gi_pages_used += stats.gi_pages_used;
    gi_direct_invalidated += stats.gi_direct_invalidated;
    // Every camera of a scene counts the same emitters as active and simulated: kept, not summed.
    active_particle_emitters = (std::max)(active_particle_emitters, stats.active_particle_emitters);
    simulated_particle_emitters = (std::max)(simulated_particle_emitters, stats.simulated_particle_emitters);
    active_particles = (std::max)(active_particles, stats.active_particles);
    simulated_particles = (std::max)(simulated_particles, stats.simulated_particles);
    drawn_particle_emitters += stats.drawn_particle_emitters;
    drawn_particles += stats.drawn_particles;
    drawn_particles_batches += stats.drawn_particles_batches;
    skipped_particle_emitters += stats.skipped_particle_emitters;
    skipped_particles += stats.skipped_particles;
    sorted_particle_keys += stats.sorted_particle_keys;
    scene_collision_particles += stats.scene_collision_particles;
    gi_lit_particle_emitters += stats.gi_lit_particle_emitters;
    drawn_decals += stats.drawn_decals;
    decal_draws += stats.decal_draws;
    decal_buffer_runs += stats.decal_buffer_runs;
    post_process_material_passes += stats.post_process_material_passes;
    drawn_translucent_models += stats.drawn_translucent_models;
    drawn_translucent_submeshes += stats.drawn_translucent_submeshes;
    drawn_dynamic_renderers += stats.drawn_dynamic_renderers;
    drawn_dynamic_batches += stats.drawn_dynamic_batches;
    drawn_terrain_patches += stats.drawn_terrain_patches;
    terrain_draws += stats.terrain_draws;
    drawn_foliage_instances += stats.drawn_foliage_instances;
    foliage_draws += stats.foliage_draws;
    visible_foliage_cells += stats.visible_foliage_cells;
    has_gpu_foliage |= stats.has_gpu_foliage;
    clusters.add(stats.clusters);
    shadow_clusters.add(stats.shadow_clusters);
    if(stats.gpu_counts)
    {
        gpu_counts = gpu_counts.value_or(gpu_draw_counts{});
        gpu_counts->add(*stats.gpu_counts);
    }

    add_batch_stats(stats.batching_stats);
}

} // namespace rendering
} // namespace unravel
