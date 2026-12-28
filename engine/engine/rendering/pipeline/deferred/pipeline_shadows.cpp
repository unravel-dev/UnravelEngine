#include "pipeline_internal.h"

namespace unravel
{
namespace
{
namespace ANONYMOUS
{
using namespace rendering::deferred_detail;

} // namespace ANONYMOUS
} // namespace

namespace rendering
{

namespace
{
/// Copies into @p light_casters the casters whose world bounds reach into a local light's
/// bounding sphere (world space). A caster wholly outside it is beyond the light's reach:
/// every ray from the light to a lit receiver stays inside that volume, so such a caster has
/// nothing to shadow. Both lists are pipeline-owned scratch whose clear() keeps the storage -
/// once warmed up this allocates nothing, and it reads nothing but the contiguous list.
void cull_shadow_casters(const shadow::shadow_map_models_t& static_casters,
                         const shadow::shadow_map_models_t& dynamic_casters,
                         const shadow::shadow_map_models_t& instanced_casters,
                         const math::bsphere& light_sphere,
                         shadow::shadow_map_models_t& light_casters)
{
    APP_SCOPE_PERF("Rendering/Shadow Caster Cull Per Light");
    light_casters.clear();
    const float radius_squared = light_sphere.radius * light_sphere.radius;
    const auto keep_casters_in_range = [&](const shadow::shadow_map_models_t& casters)
    {
        for(const auto& caster : casters)
        {
            const math::vec3 to_closest =
                caster.world_bounds.closest_point(light_sphere.position) - light_sphere.position;
            if(math::dot(to_closest, to_closest) <= radius_squared)
            {
                light_casters.emplace_back(caster);
            }
        }
    };
    keep_casters_in_range(static_casters);
    keep_casters_in_range(dynamic_casters);
    keep_casters_in_range(instanced_casters);
}
} // namespace

auto deferred::refresh_shadow_casters(scene& scn, layer_mask render_mask) -> model_render_records&
{
    auto& records = model_render_records::get_current(*scn.registry);
    const uint64_t current_revision = get_shadow_caster_revision(*scn.registry);
    // The revision counts per registry: another scene's lists can sit at the same number with other entities.
    const bool lists_retired = scn.registry.get() != shadow_casters_registry_ ||
                               current_revision != shadow_casters_revision_ ||
                               render_mask.mask != shadow_casters_mask_.mask;

    if(lists_retired)
    {
        APP_SCOPE_PERF("Rendering/Shadow Casters Rebuild");
        // The ONE walk over every model in the scene. Everything the split depends on -
        // membership, static-ness, a static caster's bounds - is behind the revision, so in a
        // steady scene this does not run again.
        shadow_static_casters_.clear();
        shadow_dynamic_casters_.clear();
        gather_shadow_casters(scn,
                              render_mask,
                              [&](entt::handle entity, uint32_t slot, const model_cull_record& record)
                              {
                                  auto& casters = record.is_static ? shadow_static_casters_ : shadow_dynamic_casters_;
                                  casters.emplace_back(
                                      shadow::shadow_visibility_data{entity, record.world_bounds, nullptr, nullptr, slot});
                              });
        shadow_casters_registry_ = scn.registry.get();
        shadow_casters_revision_ = current_revision;
        shadow_casters_mask_ = render_mask;
        shadow_casters_frame_ = gfx::get_render_frame();
        return records;
    }

    const uint64_t frame = gfx::get_render_frame();
    if(shadow_casters_frame_ == frame)
    {
        return records;
    }
    shadow_casters_frame_ = frame;

    APP_SCOPE_PERF("Rendering/Shadow Casters Refresh Movers");
    // Movers only: their bounds changed because they moved, which is not a membership change.
    // Static casters keep the bounds captured at the rebuild - a change there bumped the
    // revision and took the branch above.
    for(auto& caster : shadow_dynamic_casters_)
    {
        if(const auto* record = records.find(caster.slot))
        {
            caster.world_bounds = record->world_bounds;
        }
    }
    return records;
}

namespace
{
/// How much of @p camera's view a light reaching @p reach covers: its angular radius, up to 1 from inside it. The
/// shadow atlas keeps the resolution of the lights that cover more the longest.
auto get_shadow_importance(const camera& camera, const math::bsphere& reach) -> float
{
    const float distance = math::distance(camera.get_position(), reach.position);
    return reach.radius / math::max(distance, math::max(reach.radius, 1e-4f));
}

/// Whether a run draws no shadows of @p l, which stands at @p position, because the light is past its draw distance
/// from the run's @p viewer (run_context::get_light_viewer). The shadow coverage view shows them at any distance.
auto is_past_draw_distance(const light& l, const math::vec3& position, const hpp::optional<math::vec3>& viewer) -> bool
{
    return viewer && !l.shadow_params.show_coverage && l.compute_draw_fade(position, *viewer) <= 0.0f;
}
} // namespace

auto deferred::gather_shadow_lights(scene& scn, const camera& camera, const feature_limits& limits)
    -> shadow::casting_lights
{
    shadow_lights_.clear();
    shadow::casting_lights casting;
    const auto viewer = current_run_->get_light_viewer();
    scn.registry->view<transform_component, light_component>().each(
        [&](auto e, auto&& transform_comp, auto&& light_comp)
        {
            const auto& settings = light_comp.get_light();
            if(!settings.draws_shadows())
            {
                light_comp.release_shadowmap_generator();
                return;
            }
            // No view needs the shadows of a light that is off or adds no light. It keeps its maps, so switching it
            // back on is cheap.
            if(!scn.registry->all_of<active_component>(e) || !light_comp.is_enabled() ||
               !ANONYMOUS::is_light_needed(settings, light_comp.get_linear_color()))
            {
                return;
            }
            casting.has_any = true;
            casting.has_soft = casting.has_soft || settings.shadow_params.type == sm_impl::vsm;

            // What this camera does not need another view of the frame may still.
            const auto frame = light_component::get_light_frame(transform_comp.get_transform_global());
            if(is_past_draw_distance(settings, frame.get_position(), viewer))
            {
                return;
            }
            const auto reach = settings.compute_world_bounds_sphere(frame.get_position(), frame.z_unit_axis());
            if(!camera.get_frustum().test_sphere(reach))
            {
                return;
            }
            auto& generator = light_comp.acquire_shadowmap_generator(shadow_resources_);
            shadow_lights_.push_back({&generator, limit_light(settings, limits), frame, reach});
        });
    return casting;
}

void deferred::reserve_shadow_atlas_tiles(const camera& camera)
{
    shadow_atlas_requests_.clear();
    for(const auto& item : shadow_lights_)
    {
        if(shadow::shadowmap_generator::uses_shadow_atlas(item.settings))
        {
            const float importance = get_shadow_importance(camera, item.reach);
            shadow_atlas_requests_.push_back(item.generator->make_atlas_request(item.settings, importance));
        }
    }
    // Every view reserves, with or without lights: a new frame first takes back the tiles no view asked for.
    shadow::shadow_atlas::get().reserve(shadow_atlas_requests_);
}

void deferred::build_shadows(scene& scn,
                             const camera& camera,
                             const feature_limits& limits,
                             layer_mask render_mask)
{
    APP_SCOPE_PERF("Rendering/Shadow Generation Pass");

    skipped_shadow_lights_ = 0;
    shadow_resources_->begin_run(limits, gather_shadow_lights(scn, camera, limits));
    // Before any light renders: reserving can grow the atlas or step lights down, which moves tiles.
    reserve_shadow_atlas_tiles(camera);

    const bool has_render_mask = render_mask.mask != layer_reserved::everything_layer;
    // Null until a light needs the casters.
    model_render_records* records = nullptr;
    for(const auto& item : shadow_lights_)
    {
        // A local light's maps are the same for every view of the frame: the first one that resolves them serves the
        // rest (shadowmap_generator::is_settled_this_frame). The cascades fit the view being rendered, and a render
        // mask picks its casters, so those render for each.
        const bool is_view_dependent = item.settings.type == light_type::directional || has_render_mask;
        if(is_view_dependent || !item.generator->is_settled_this_frame())
        {
            if(records == nullptr)
            {
                records = &refresh_shadow_casters(scn, render_mask);
            }
            render_light_shadows(item, *records, camera);
            count_shadow_casters(*item.generator);
        }
        skipped_shadow_lights_ += item.generator->is_out_of_passes() ? 1u : 0u;
    }
    warn_of_skipped_shadows();
}

void deferred::render_light_shadows(const shadow_light& item, model_render_records& records, const camera& camera)
{
    APP_SCOPE_PERF("Rendering/Shadow Generation Pass Per Light");

    auto& generator = *item.generator;
    generator.update(camera, item.settings, item.frame);
    gather_light_casters(item);
    // Nothing in reach: skip, unless the maps still show casters that have since left.
    if(shadow_light_casters_.empty() && !generator.needs_clear())
    {
        generator.mark_resolved();
        return;
    }

    APP_SCOPE_PERF("Rendering/Shadow Generation Pass Per Light After Cull");
    generator.generate_shadowmaps(shadow_light_casters_, records, camera, &stats_);
}

void deferred::count_shadow_casters(const shadow::shadowmap_generator& generator)
{
    // A light left without a map culls nothing: it has no shadow at all.
    if(!pipeline_stats::are_view_counts_requested() || !generator.has_shadow_map())
    {
        return;
    }
    const uint32_t held = generator.count_held_casters(shadow_light_casters_);
    stats_.held_shadow_casters += held;
    stats_.culled_shadow_casters += uint32_t(shadow_static_casters_.size() + shadow_dynamic_casters_.size()) - held;
}

void deferred::gather_light_casters(const shadow_light& item)
{
    if(item.settings.type != light_type::directional)
    {
        cull_shadow_casters(shadow_static_casters_,
                            shadow_dynamic_casters_,
                            instance_source_casters_,
                            item.reach,
                            shadow_light_casters_);
        return;
    }
    // A directional light reaches every caster; its generator culls them against the view.
    shadow_light_casters_.assign(shadow_static_casters_.begin(), shadow_static_casters_.end());
    shadow_light_casters_.insert(shadow_light_casters_.end(),
                                 shadow_dynamic_casters_.begin(),
                                 shadow_dynamic_casters_.end());
    // A probe's cascades are its own, and a capture does not keep one moment of the sources' motion.
    if(current_run_->is_camera_run())
    {
        shadow_light_casters_.insert(shadow_light_casters_.end(),
                                     instance_source_casters_.begin(),
                                     instance_source_casters_.end());
    }
}

void deferred::warn_of_skipped_shadows()
{
    if(skipped_shadow_lights_ == 0u || has_warned_of_skipped_shadows_)
    {
        return;
    }
    has_warned_of_skipped_shadows_ = true;
    APPLOG_WARNING("A frame updates more shadows than it has room for, and {} lights shine without theirs. Turn Casts "
                   "Shadows off on some of the lights in view or give them a Max Draw Distance.",
                   skipped_shadow_lights_);
}

void deferred::gather_instance_sources(scene& scn, const camera& camera, layer_mask render_mask)
{
    instance_sources_.clear();
    instance_source_casters_.clear();
    APP_SCOPE_PERF("Rendering/Gather Instance Sources");
    const math::vec3 eye = camera.get_position();
    const ps_soa::particle_quality& quality = ps_soa::get_quality();
    scn.registry->view<transform_component, particle_emitter_component, active_component>().each(
        [&](auto entity, auto&& transform_comp, auto&& emitter, auto&& active)
        {
            if(!emitter.is_enabled() || !emitter.is_mesh_render() || !is_on_rendered_layer(*scn.registry, entity, render_mask))
            {
                return;
            }
            const math::bbox& bounds = emitter.get_mesh_bounds();
            const math::bbox emitter_bounds = emitter.get_world_bounds();
            // The same gates as the billboards: beyond the draw distance or smaller on screen than the project
            // allows, the emitter is not drawn (and renderer-based culling freezes it).
            const float max_draw_distance = emitter.get_max_draw_distance();
            if(max_draw_distance > 0.0f &&
               math::distance(eye, math::clamp(eye, emitter_bounds.min, emitter_bounds.max)) > max_draw_distance)
            {
                return;
            }
            if(quality.min_screen_size > 0.0f && get_particle_screen_size(camera, emitter_bounds, eye) < quality.min_screen_size)
            {
                return;
            }
            const bool has_particles = bounds.is_populated() && !emitter.get_mesh_transforms().empty();
            const bool is_visible = has_particles && camera.test_aabb(bounds);
            if(is_visible || camera.test_aabb(emitter_bounds))
            {
                emitter.set_last_render_frame(uint64_t(gfx::get_render_frame()));
            }
            if(is_visible)
            {
                instance_sources_.push_back(&emitter);
            }
            if(has_particles && emitter.get_mesh_cast_shadows())
            {
                instance_source_casters_.push_back(
                    shadow::shadow_visibility_data{entt::handle(*scn.registry, entity), bounds, &emitter});
            }
        });
    // Scripted instance draws are culled tile by tile: each cluster is a source of its own for the camera and the
    // shadow cascades. They belong to no entity, but to the scene scripts run in: other scenes (thumbnails, prefab
    // editing) do not draw them. Their instances are packed once for every pass of the frame.
    if(&scn != &engine::context().get_cached<ecs>().get_scene())
    {
        return;
    }
    auto& instanced_draws = engine::context().get_cached<rendering_system>().get_instanced_draws();
    const auto& clusters = instanced_draws.get_clusters();
    if(!clusters.empty())
    {
        instanced_draws.prepare(instanced_layout::base, is_baked_animation_active());
    }
    for(const auto& cluster : clusters)
    {
        if((cluster.get_layer_mask() & render_mask.mask) == 0)
        {
            continue;
        }
        const math::bbox& bounds = cluster.get_mesh_bounds();
        if(camera.test_aabb(bounds))
        {
            instance_sources_.push_back(&cluster);
        }
        if(cluster.casts_shadow())
        {
            instance_source_casters_.push_back(shadow::shadow_visibility_data{entt::handle{}, bounds, &cluster});
        }
    }
}

} // namespace rendering
} // namespace unravel
