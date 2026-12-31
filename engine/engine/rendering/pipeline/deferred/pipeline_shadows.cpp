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

auto deferred::gather_shadow_lights(const run_context& run) -> shadow::casting_lights
{
    shadow_lights_.clear();
    shadow::casting_lights casting;
    scene& scn = run.scn;
    const auto viewer = run.get_light_viewer();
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

            // What this view does not need another view of the frame may still.
            const auto frame = light_component::get_light_frame(transform_comp.get_transform_global());
            if(is_past_draw_distance(settings, frame.get_position(), viewer))
            {
                return;
            }
            const auto reach = settings.compute_world_bounds_sphere(frame.get_position(), frame.z_unit_axis());
            if(!run.sees(reach))
            {
                return;
            }
            auto& generator = light_comp.acquire_shadowmap_generator(shadow_resources_);
            shadow_lights_.push_back({&generator, limit_light(settings, run.params.limits), frame, reach});
        });
    return casting;
}

void deferred::reserve_shadow_atlas_tiles(const camera& render_cam)
{
    shadow_atlas_requests_.clear();
    for(const auto& item : shadow_lights_)
    {
        if(shadow::shadowmap_generator::uses_shadow_atlas(item.settings))
        {
            const float importance = get_shadow_importance(render_cam, item.reach);
            shadow_atlas_requests_.push_back(item.generator->make_atlas_request(item.settings, importance));
        }
    }
    // Every view reserves, with or without lights: a new frame first takes back the tiles no view asked for.
    shadow::shadow_atlas::get().reserve(shadow_atlas_requests_);
}

void deferred::build_shadows(const run_context& run)
{
    APP_SCOPE_PERF("Rendering/Shadow Generation Pass");

    skipped_shadow_lights_ = 0;
    // A probe capture is no view of the statistics.
    gpu_frame_counts* counts = run.is_camera_run() && gpu_counts_.is_counting() ? &gpu_counts_ : nullptr;
    shadow_resources_->begin_run(
        run.params.limits,
        gather_shadow_lights(run),
        {.store = find_cluster_store(run), .counts = counts, .pyramids = &hiz_pass_, .targets = &run.rview});
    // Before any light renders: reserving can grow the atlas or step lights down, which moves tiles.
    reserve_shadow_atlas_tiles(run.render_cam);

    const bool has_render_mask = run.culling.layers.mask != layer_reserved::everything_layer;
    auto& records = model_render_records::get_current(*run.scn.registry);
    const bool is_counting = pipeline_stats::are_view_counts_requested() && !shadow_lights_.empty();
    const uint32_t caster_count = is_counting ? records.count_shadow_casters(run.culling.layers) : 0;
    for(const auto& item : shadow_lights_)
    {
        // A local light's maps are the same for every view of the frame: the first one that resolves them serves the
        // rest (shadowmap_generator::is_settled_this_frame). The cascades fit the view the run culls for, and a render
        // mask picks its casters, so those render for each.
        const bool is_view_dependent = item.settings.type == light_type::directional || has_render_mask;
        if(is_view_dependent || !item.generator->is_settled_this_frame())
        {
            render_light_shadows(run, item, records);
            // A light left without a map culls nothing: it has no shadow at all.
            if(is_counting && item.generator->has_shadow_map())
            {
                stats_.culled_shadow_casters += caster_count - item.generator->count_held_casters(shadow_light_casters_);
            }
        }
        skipped_shadow_lights_ += item.generator->is_out_of_passes() ? 1u : 0u;
    }
    warn_of_skipped_shadows();
    if(auto* cluster_draws = shadow_resources_->get_cluster_draws(); cluster_draws != nullptr && run.is_camera_run())
    {
        stats_.shadow_clusters.add(cluster_draws->get_stats());
    }
}

void deferred::render_light_shadows(const run_context& run, const shadow_light& item, model_render_records& records)
{
    APP_SCOPE_PERF("Rendering/Shadow Generation Pass Per Light");

    auto& generator = *item.generator;
    generator.update(run.culling.cam, item.settings, item.frame);
    gather_light_casters(run, item, records);
    // Nothing in reach: skip, unless the maps still show casters that have since left.
    if(shadow_light_casters_.empty() && !generator.needs_clear())
    {
        generator.mark_resolved();
        return;
    }

    APP_SCOPE_PERF("Rendering/Shadow Generation Pass Per Light After Cull");
    generator.generate_shadowmaps(shadow_light_casters_, records, run.culling.cam, &stats_);
}

void deferred::gather_light_casters(const run_context& run, const shadow_light& item, const model_render_records& records)
{
    APP_SCOPE_PERF("Rendering/Shadow Caster Cull Per Light");
    const shadow::caster_test find_views = item.generator->make_caster_test(run.culling.cam);
    records.get_index().query(find_views, caster_hits_);

    shadow_light_casters_.clear();
    shadow_moving_casters_.clear();
    caster_hits_.for_each(
        [&](uint32_t slot, uint8_t view_mask)
        {
            const auto& record = *records.find(slot);
            if(!record.casts_shadow_on(run.culling.layers))
            {
                return;
            }
            auto& casters = record.is_static ? shadow_light_casters_ : shadow_moving_casters_;
            const auto entity = run.scn.create_handle(records.get_entity(slot));
            casters.push_back({entity, record.world_bounds, nullptr, nullptr, slot, view_mask});
        });
    // After those that stand still, whose places a mover that comes or goes then leaves as they were.
    shadow_light_casters_.insert(shadow_light_casters_.end(), shadow_moving_casters_.begin(), shadow_moving_casters_.end());

    // A probe's cascades are its own, and a capture does not keep one moment of the sources' motion.
    if(item.settings.type == light_type::directional && !run.is_camera_run())
    {
        return;
    }
    for(const auto& source : instance_source_casters_)
    {
        if(const uint8_t view_mask = find_views(source.world_bounds); view_mask != 0u)
        {
            shadow_light_casters_.push_back(source);
            shadow_light_casters_.back().view_mask = view_mask;
        }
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

void deferred::gather_instance_sources(scene& scn, const culling_view& culling)
{
    instance_sources_.clear();
    instance_source_casters_.clear();
    APP_SCOPE_PERF("Rendering/Gather Instance Sources");
    const camera& culling_cam = culling.cam;
    const math::vec3 culling_eye = culling_cam.get_position();
    const ps_soa::particle_quality& quality = ps_soa::get_quality();
    scn.registry->view<transform_component, particle_emitter_component, active_component>().each(
        [&](auto entity, auto&& transform_comp, auto&& emitter, auto&& active)
        {
            if(!emitter.is_enabled() || !emitter.is_mesh_render() || !is_on_rendered_layer(*scn.registry, entity, culling.layers))
            {
                return;
            }
            const math::bbox& bounds = emitter.get_mesh_bounds();
            const math::bbox emitter_bounds = emitter.get_world_bounds();
            // The same gates as the billboards: beyond the draw distance or smaller on screen than the project
            // allows, the emitter is not drawn (and renderer-based culling freezes it).
            const float max_draw_distance = emitter.get_max_draw_distance();
            if(max_draw_distance > 0.0f &&
               math::distance(culling_eye, math::clamp(culling_eye, emitter_bounds.min, emitter_bounds.max)) > max_draw_distance)
            {
                return;
            }
            if(quality.min_screen_size > 0.0f && get_particle_screen_size(culling_cam, emitter_bounds, culling_eye) < quality.min_screen_size)
            {
                return;
            }
            const bool has_particles = bounds.is_populated() && !emitter.get_mesh_transforms().empty();
            const bool is_visible = has_particles && culling_cam.test_aabb(bounds);
            if(is_visible || culling_cam.test_aabb(emitter_bounds))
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
        if((cluster.get_layer_mask() & culling.layers.mask) == 0)
        {
            continue;
        }
        const math::bbox& bounds = cluster.get_mesh_bounds();
        if(culling_cam.test_aabb(bounds))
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
