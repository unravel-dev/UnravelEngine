#include "rendering_system.h"
#include <engine/rendering/wind.h>
#include <engine/terrain/ecs/systems/terrain_system.h>
#include <engine/foliage/ecs/systems/foliage_system.h>
#include "particle_system.h"

#include <engine/ui/ecs/systems/ui_system.h>
#include <engine/rendering/clusters/cluster_store.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <engine/rendering/pipeline/pipeline.h>
#include <engine/rendering/pipeline/passes/pass_helpers.h>
#include <engine/rendering/render_texture.h>
#include <engine/rendering/shadow_resources.h>
#include <engine/assets/asset_manager.h>
#include <engine/rendering/render_feature_support.h>
#include <engine/profiler/profiler.h>
#include <graphics/render_pass.h>

#include <engine/animation/ecs/systems/animation_system.h>
#include <engine/animation/ecs/systems/rig_system.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/systems/transform_system.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/play_mode.h>

#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/components/decal_component.h>
#include <engine/rendering/ecs/components/line_component.h>
#include <engine/rendering/ecs/components/trail_component.h>

#include <engine/rendering/ecs/systems/camera_system.h>
#include <engine/rendering/ecs/systems/model_system.h>
#include <engine/rendering/ecs/systems/reflection_probe_system.h>
#include <engine/rendering/ecs/systems/skylight_system.h>
#include <engine/settings/settings.h>

namespace unravel
{
namespace
{
/**
 * @brief How a camera run renders the view its host shows: with the project's graphics settings (the feature
 * limits bound the effects the camera and its volumes ask for, the scene renders at the render scale) unless
 * the view asks for the engine's defaults, and with the view's own choices over them.
 */
void apply_view_params(rtti::context& ctx,
                       rendering::pipeline::run_params& params,
                       const view_render_params& view,
                       const camera_component& camera_comp)
{
    params.is_being_edited = view.is_being_edited;
    params.render_resolution = view.render_resolution;
    params.needs_output_depth = view.needs_output_depth;
    // The probe face budget is a graphics setting: a view on the engine's defaults bakes its probes whole.
    params.shares_probe_face_budget = view.settings_use == graphics_settings_use::project;
    // What the device cannot run stays off in every view, the engine's defaults included.
    const auto& support = get_render_feature_support();
    auto limits = support.get_device_limits();
    if(view.settings_use == graphics_settings_use::project && ctx.has<settings>())
    {
        const auto& graphics = ctx.get<settings>().graphics;
        limits = intersect_feature_limits(graphics.limits, limits);
        params.render_scale = graphics.render_scale;
        params.draws_clusters = graphics.draws_clusters();
        params.cluster_pixel_error = ctx.get_cached<rendering_system>().get_cluster_pixel_error(ctx);
        params.fills_cluster_triangles = graphics.cluster_small_triangles;
    }
    // A camera's own Allowed Features only lower what the project and the device allow.
    if(camera_comp.get_limits_features())
    {
        limits = intersect_feature_limits(camera_comp.get_feature_limits(), limits);
    }
    rendering::pipeline::apply_feature_limits(params, limits);
    rendering::pipeline::apply_feature_support(params, support);
    rendering::pipeline::hand_view_over_to_gi(params);
    switch(camera_comp.get_background())
    {
        case camera_background::color:
            params.background_color = camera_comp.get_background_color();
            break;
        case camera_background::transparent:
            rendering::pipeline::apply_transparent_background(params);
            break;
        case camera_background::sky:
            break;
    }
    if(view.render_scale)
    {
        params.render_scale = *view.render_scale;
    }
    if(!view.post_process_materials)
    {
        params.post_process_materials.clear();
    }
    params.replace_lit_image = view.replace_lit_image;
    if(view.finishes_with_scene_light)
    {
        rendering::pipeline::apply_scene_light_finish(params);
    }
}
} // namespace

auto rendering_system::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    auto& ev = ctx.get_cached<events>();

    ev.on_frame_update.connect(sentinel_,
                               frame_update_priority::script_draws_reset,
                               this,
                               &rendering_system::reset_script_draws);
    ev.on_frame_end.connect(sentinel_, 1000, this, &rendering_system::on_frame_end);
    ev.on_play_begin.connect(sentinel_, 1000, this, &rendering_system::on_play_begin);
    ev.on_play_end.connect(sentinel_, -10, this, &rendering_system::on_play_end);

    baked_animations_.init();
    // Before any pipeline loads its programs: those that read shadows link with these uniforms.
    shadow_resources_ = std::make_shared<shadow::shadow_resources>();
    morph_deformer_ = std::make_unique<morph_deformer>();
    morph_deformer_->init(ctx);
    return true;
}

auto rendering_system::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    baked_animations_.clear();
    baked_animations_.destroy();
    morph_deformer_.reset();
    shadow_resources_.reset();
    cluster_store_.reset();
    material_instances_.clear();
    render_textures_.clear();
    debug_draws_.clear();
    debug_draw_renderer_.release();
    return true;
}

void rendering_system::on_play_begin(rtti::context& ctx)
{
    // What a trail left while the scene was edited does not follow it into the game.
    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    registry.view<trail_component>().each(
        [](auto /*entity*/, auto&& trail)
        {
            trail.clear();
        });
}

void rendering_system::on_play_end(rtti::context& ctx)
{
    // Scripts make draws, bakes and material instances in play mode; their scripts are gone now.
    instanced_draws_.clear();
    debug_draws_.end_play();
    baked_animations_.clear();
    material_instances_.clear();
    release_render_textures();
    decal_component::max_transient_decals = decal_component::DEFAULT_MAX_TRANSIENT_DECALS;
}

void rendering_system::reset_script_draws(rtti::context& ctx, const frame_times& times)
{
    // Scripts draw their instances again in every frame they update. While the game is paused they draw nothing
    // new, so the last draws stay on screen.
    const auto& play = ctx.get_cached<play_mode>();
    const bool scripts_update = !play.is_simulation_running() || !play.is_simulation_paused();
    if(scripts_update)
    {
        instanced_draws_.clear();
    }
    // Durations count game time in play, so a pause and the time scale hold them; outside play, real time.
    const auto elapsed = play.is_simulation_running() ? times.scaled : times.real;
    debug_draws_.begin_frame(scripts_update, double(elapsed.count()));
    baked_animations_.reclaim_released();
}

void rendering_system::on_frame_end(rtti::context& ctx, const frame_times& times)
{
    APP_SCOPE_PERF("Rendering/On Frame End");
    instanced_draws_.end_frame();
    update_cluster_store(ctx);
    update_cluster_frame_budget(ctx);
}

auto rendering_system::get_instanced_draws() -> instanced_draw_list&
{
    return instanced_draws_;
}

auto rendering_system::get_debug_draws() -> debug_draw_list&
{
    return debug_draws_;
}

auto rendering_system::get_baked_animations() -> baked_animation_store&
{
    return baked_animations_;
}

auto rendering_system::get_shadow_resources() const -> const std::shared_ptr<shadow::shadow_resources>&
{
    return shadow_resources_;
}

auto rendering_system::get_cluster_store() -> cluster_store&
{
    if(!cluster_store_)
    {
        cluster_store_ = std::make_shared<cluster_store>();
    }
    return *cluster_store_;
}

void rendering_system::update_cluster_store(rtti::context& ctx)
{
    if(!cluster_store_)
    {
        return;
    }
    // Closing a project removes its settings before the frame ends.
    if(ctx.has<settings>() && ctx.get<settings>().graphics.draws_clusters())
    {
        // For the meshes that were drawn by views which do not run any more.
        cluster_store_->update();
    }
    else
    {
        cluster_store_.reset();
        shadow_resources_->release_cluster_draws();
    }
}

auto rendering_system::get_cluster_pixel_error(rtti::context& ctx) const -> float
{
    const auto& graphics = ctx.get<settings>().graphics;
    return cluster_frame_budget_.get_pixel_error(graphics.get_cluster_pixel_error(), settings::graphics_settings::max_cluster_pixel_error);
}

void rendering_system::update_cluster_frame_budget(rtti::context& ctx)
{
    // Without a store nothing draws from clusters, and the settings may be gone (update_cluster_store).
    if(!cluster_store_ || !ctx.get<settings>().graphics.has_cluster_frame_budget())
    {
        cluster_frame_budget_.reset();
        return;
    }
    cluster_frame_budget_.update(float(gfx::get_frame_gpu_ms(*bgfx::getStats())), ctx.get<settings>().graphics.cluster_frame_budget_ms);
}

auto rendering_system::create_material_instance(const asset_handle<material>& shared) -> uint32_t
{
    if(!shared.is_valid())
    {
        return 0;
    }
    auto instance = std::make_shared<material_instance>();
    instance->set_shared_material(shared);
    const uint32_t id = next_material_instance_id_++;
    material_instances_.emplace(id, std::move(instance));
    return id;
}

auto rendering_system::find_material_instance(uint32_t id) const -> std::shared_ptr<material_instance>
{
    const auto found = material_instances_.find(id);
    return found != material_instances_.end() ? found->second : nullptr;
}

void rendering_system::release_material_instance(uint32_t id)
{
    material_instances_.erase(id);
}

auto rendering_system::create_render_texture(const render_texture_desc& desc) -> asset_handle<gfx::texture>
{
    auto texture = make_render_texture(desc);
    if(!texture)
    {
        return {};
    }
    // Under a key no file has: the asset lives in memory alone.
    const auto key = fmt::format("runtime:/render_textures/{}{}", next_render_texture_id_++, ex::get_render_texture_format());
    auto handle = engine::context().get_cached<asset_manager>().get_asset_from_instance<gfx::texture>(key, std::move(texture));
    render_textures_.push_back(handle);
    return handle;
}

void rendering_system::release_render_texture(const hpp::uuid& uid)
{
    const auto found = std::find_if(render_textures_.begin(),
                                    render_textures_.end(),
                                    [&](const asset_handle<gfx::texture>& texture)
                                    {
                                        return texture.uid() == uid;
                                    });
    if(found == render_textures_.end())
    {
        return;
    }
    engine::context().get_cached<asset_manager>().unload_asset<gfx::texture>(found->id());
    render_textures_.erase(found);
}

void rendering_system::release_render_textures()
{
    auto& am = engine::context().get_cached<asset_manager>();
    for(const auto& texture : render_textures_)
    {
        am.unload_asset<gfx::texture>(texture.id());
    }
    render_textures_.clear();
}

void rendering_system::set_debug_pass(const hpp::optional<int>& pass)
{
    debug_pass_ = pass;
}

namespace
{
/// Once a frame for the renderers whose geometry follows the time: a trail takes where its entity is and ages its
/// points. The runs that draw them bring their materials up to date.
void update_dynamic_renderers(scene& scn, const frame_times& times)
{
    const float dt = times.scaled.count();
    auto& registry = *scn.registry;
    registry.view<transform_component, trail_component, active_component>().each(
        [dt](auto /*entity*/, auto&& transform, auto&& trail, auto&& /*active*/)
        {
            trail.update(transform.get_transform_global(), dt);
        });
}

/// Ages the decals that fade over time (Fade In, Lifetime) while the simulation runs, and destroys those whose Remove
/// After Fade holds once they have faded out. Edit mode and a paused play leave every age alone.
void update_decal_lifetimes(rtti::context& ctx, scene& scn, const frame_times& times)
{
    if(!ctx.has<play_mode>())
    {
        return;
    }
    const auto& play = ctx.get_cached<play_mode>();
    if(!play.is_simulation_running() || play.is_simulation_paused())
    {
        return;
    }
    const float dt = times.scaled.count();
    std::vector<entt::entity> faded;
    std::vector<decal_component*> transient;
    scn.registry->view<decal_component>().each(
        [&](entt::entity entity, decal_component& decal)
        {
            if(decal.is_transient)
            {
                transient.push_back(&decal);
            }
            if(decal.lifetime <= 0.0f && decal.fade_in <= 0.0f && !decal.is_transient)
            {
                return;
            }
            decal.age += dt;
            if(decal.remove_after_fade && decal.has_faded_out())
            {
                faded.push_back(entity);
            }
        });
    // Past the budget, the oldest transient decals fade out now and go.
    if(transient.size() > decal_component::max_transient_decals)
    {
        const size_t excess = transient.size() - decal_component::max_transient_decals;
        std::partial_sort(transient.begin(),
                          transient.begin() + std::ptrdiff_t(excess),
                          transient.end(),
                          [](const decal_component* a, const decal_component* b)
                          {
                              return a->age > b->age;
                          });
        for(size_t i = 0; i < excess; ++i)
        {
            auto& decal = *transient[i];
            const float fading_since = decal.age - decal.fade_in;
            if(decal.lifetime <= 0.0f || fading_since < decal.lifetime)
            {
                decal.lifetime = std::max(fading_since, 0.0001f);
                decal.fade_out = std::min(decal.fade_out > 0.0f ? decal.fade_out : decal_component::TRANSIENT_OVERFLOW_FADE_OUT,
                                          decal_component::TRANSIENT_OVERFLOW_FADE_OUT);
                decal.remove_after_fade = true;
            }
        }
    }
    for(const auto entity : faded)
    {
        scene::destroy_entity(scn.create_handle(entity));
    }
}
} // namespace

void rendering_system::on_frame_update(scene& scn, const frame_times& times)
{
    APP_SCOPE_PERF("Rendering/On Frame Update");
    auto& ctx = engine::context();
    // Rigs drawn from their transforms get their input pose back before anything animates them.
    ctx.get_cached<rig_system>().restore_deferred(*scn.registry);
    ctx.get_cached<transform_system>().on_frame_update(scn, times);
    ctx.get_cached<camera_system>().on_frame_update(scn, times);
    ctx.get_cached<model_system>().on_frame_update(scn, times);
    ctx.get_cached<animation_system>().on_frame_update(scn, times);
    ctx.get_cached<reflection_probe_system>().on_frame_update(scn, times);
    ctx.get_cached<skylight_system>().on_frame_update(scn, times);
    update_decal_lifetimes(ctx, scn, times);
    update_dynamic_renderers(scn, times);
    ctx.get_cached<terrain_system>().on_frame_update(scn, times);
    ctx.get_cached<foliage_system>().on_frame_update(scn, times);
    advance_scene_winds(*scn.registry, times.scaled.count());
}

void rendering_system::on_frame_before_render(scene& scn, const frame_times& times)
{
    APP_SCOPE_PERF("Rendering/On Frame Before Render");
    auto& ctx = engine::context();
    // Rig modifiers (IK, spring bones) pose the bones for skinning, then hand back the input pose.
    auto& rig = ctx.get_cached<rig_system>();
    rig.before_skinning(*scn.registry, times.scaled);
    const auto morph_models = ctx.get_cached<model_system>().on_frame_before_render(scn, times);
    rig.after_skinning(*scn.registry);
    // After the models recorded this frame's motion: a weight change marks theirs.
    if(morph_deformer_)
    {
        morph_deformer_->update(scn, morph_models);
    }
    ctx.get_cached<camera_system>().on_frame_before_render(scn, times);
    ctx.get_cached<particle_system>().on_frame_before_render(scn, times);


}

void rendering_system::on_play_begin(hpp::span<const entt::handle> entities, delta_t dt)
{
    APP_SCOPE_PERF("Rendering/On Play Begin");
    auto& ctx = engine::context();
    ctx.get_cached<transform_system>().on_play_begin(entities, dt);
    ctx.get_cached<camera_system>().on_play_begin(entities, dt);
    ctx.get_cached<model_system>().on_play_begin(entities, dt);
    ctx.get_cached<animation_system>().on_play_begin(entities, dt);
    ctx.get_cached<reflection_probe_system>().on_play_begin(entities, dt);
}

auto rendering_system::release_pipeline_resources(scene& scn) -> bool
{
    APP_SCOPE_PERF("Rendering/Release Pipeline Resources");
    scn.registry->view<camera_component>().each(
        [](auto e, auto&& camera_comp)
        {
            camera_comp.release_resources();
        });
    return true;
}

void rendering_system::release_screen_resources(scene& scn)
{
    scn.registry->view<camera_component>().each(
        [](auto /*entity*/, camera_component& camera_comp)
        {
            if(!camera_comp.has_target())
            {
                camera_comp.release_resources();
            }
        });
    screen_view_ = {};
}

namespace
{
/// How a camera with a Target renders for a host's view: with the view's graphics settings and none of what the
/// host draws over its own image.
auto make_target_view(const view_render_params& view, render_texture_image image) -> view_render_params
{
    view_render_params target_view{};
    target_view.render_screen_space = false;
    target_view.is_being_edited = view.is_being_edited;
    target_view.settings_use = view.settings_use;
    target_view.post_process_materials = view.post_process_materials;
    target_view.debug_pass = -1;
    target_view.finishes_with_scene_light = image == render_texture_image::scene_light;
    return target_view;
}
} // namespace

void rendering_system::update_ui(scene& scn,
                                 const screen_layout& screen,
                                 const usize32_t& screen_size,
                                 const frame_times& times,
                                 const view_render_params& view)
{
    auto& ctx = engine::context();
    auto& ui = ctx.get_cached<ui_system>();
    const gfx::render_pass::run_scope run;
    bool process_input = view.render_screen_space;
    ui.update_screen_space(ctx, screen_size, scn, process_input);
    ui.update_world_space(ctx, screen, scn, process_input);
    ui.render_world_space(ctx, scn, times.scaled);
}

void rendering_system::update_view_ui(entt::handle camera_ent, scene& scn, const frame_times& times, const view_render_params& view)
{
    // The view shows the camera alone, over all of it.
    const auto& size = camera_ent.get<camera_component>().get_viewport_size();
    screen_layout screen;
    screen.base = {camera_ent, urect32_t(0, 0, size.width, size.height)};
    update_ui(scn, screen, size, times, view);
}

auto rendering_system::run_camera_pipeline(const gfx::frame_buffer::ptr& output,
                                           entt::handle camera_ent,
                                           camera_component& camera_comp,
                                           scene& scn,
                                           const frame_times& times,
                                           const view_render_params& view) -> gfx::frame_buffer::ptr
{
    auto& ctx = engine::context();
    auto& pipeline_data = camera_comp.get_pipeline_data();
    auto& camera = pipeline_data.get_camera();
    auto& pipeline = pipeline_data.get_pipeline();
    auto& rview = camera_comp.get_render_view();
    if(const auto debug_pass = debug_pass_ ? debug_pass_ : view.debug_pass)
    {
        pipeline->set_debug_pass(*debug_pass);
    }
    auto params = pipeline->create_run_params(camera_ent, &scn, &camera);
    apply_view_params(ctx, params, view, camera_comp);
    const rendering::culling_view own_culling{camera, camera_comp.get_render_mask(), rview};
    const auto& culling = view.culling != nullptr ? *view.culling : own_culling;
    if(output)
    {
        pipeline->run_pipeline(output, scn, camera, rview, times.scaled, params, culling);
        return output;
    }
    return pipeline->run_pipeline(scn, camera, rview, times.scaled, params, culling);
}

void rendering_system::draw_over_camera_image(entt::handle camera_ent,
                                              camera_component& camera_comp,
                                              scene& scn,
                                              const view_render_params& view)
{
    render_debug(camera_ent, scn, view);
    if(view.draw_overlays)
    {
        view.draw_overlays(camera_comp.get_camera(), camera_comp.get_render_view());
    }
}

void rendering_system::draw_screen_ui(const gfx::frame_buffer::ptr& screen,
                                      scene& scn,
                                      const frame_times& times,
                                      const view_render_params& view)
{
    if(view.render_screen_space)
    {
        auto& ctx = engine::context();
        ctx.get_cached<ui_system>().render_screen_space(ctx, screen, scn, times.scaled);
    }
}

auto rendering_system::render_camera(const gfx::frame_buffer::ptr& output,
                                     entt::handle camera_ent,
                                     camera_component& camera_comp,
                                     scene& scn,
                                     const frame_times& times,
                                     const view_render_params& view) -> gfx::frame_buffer::ptr
{
    // The camera's render passes, its probe faces and UI included, record as one run.
    const gfx::render_pass::run_scope run;
    update_view_ui(camera_ent, scn, times, view);
    auto image = render_camera_image(output, camera_ent, camera_comp, scn, times, view);
    draw_screen_ui(image, scn, times, view);
    return image;
}

auto rendering_system::render_camera_image(const gfx::frame_buffer::ptr& output,
                                           entt::handle camera_ent,
                                           camera_component& camera_comp,
                                           scene& scn,
                                           const frame_times& times,
                                           const view_render_params& view) -> gfx::frame_buffer::ptr
{
    const gfx::render_pass::run_scope run;
    auto result = run_camera_pipeline(output, camera_ent, camera_comp, scn, times, view);
    draw_over_camera_image(camera_ent, camera_comp, scn, view);
    return result;
}

void rendering_system::render_target_camera(entt::handle camera_ent,
                                            camera_component& camera_comp,
                                            scene& scn,
                                            const frame_times& times,
                                            const view_render_params& view)
{
    const auto texture = camera_comp.get_target_texture();
    if(!texture)
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Render Target Camera");
    const gfx::render_pass::run_scope run;
    camera_comp.set_viewport_size(texture->get_size());
    auto& rview = camera_comp.get_render_view();
    // Kept between frames, and made again when the texture is another: the texture lives while its asset does.
    const auto output = acquire_frame_buffer(rview, "RENDER_TEXTURE_TARGET", {texture});
    const auto image = get_render_texture_image(*texture);
    const auto target_view = make_target_view(view, image);
    if(image == render_texture_image::scene_light)
    {
        // The run writes its float light into the texture itself, in its last pass.
        run_camera_pipeline(output, camera_ent, camera_comp, scn, times, target_view);
    }
    else
    {
        const auto picture = run_camera_pipeline({}, camera_ent, camera_comp, scn, times, target_view);
        camera_comp.get_pipeline_data().get_pipeline()->copy_to_render_texture(rview, picture, output);
    }
    camera_comp.mark_target_rendered(gfx::get_render_frame());
}

void rendering_system::render_target_cameras(scene& scn, const frame_times& times, const view_render_params& view)
{
    APP_SCOPE_PERF("Rendering/Render Target Cameras");
    const auto frame = gfx::get_render_frame();
    for(const auto camera_ent : collect_ordered_cameras(scn, camera_kind::target))
    {
        auto& camera_comp = camera_ent.get<camera_component>();
        if(camera_comp.is_target_render_due(frame))
        {
            render_target_camera(camera_ent, camera_comp, scn, times, view);
        }
    }
}

auto rendering_system::render_scene(entt::handle camera_ent,
                                    camera_component& camera_comp,
                                    scene& scn,
                                    const frame_times& times,
                                    const view_render_params& view) -> gfx::frame_buffer::ptr
{
    APP_SCOPE_PERF("Rendering/Render Scene Camera");
    return render_camera({}, camera_ent, camera_comp, scn, times, view);
}

auto rendering_system::acquire_screen(const usize32_t& size) -> gfx::frame_buffer::ptr
{
    const auto& texture = screen_view_.tex_acquire("SCREEN",
                                                   {.size = size, .format = bgfx::TextureFormat::RGBA8, .flags = BGFX_TEXTURE_RT});
    return acquire_frame_buffer(screen_view_, "SCREEN", {texture});
}

void rendering_system::clear_screen(const gfx::frame_buffer::ptr& screen)
{
    gfx::render_pass pass("Screen Clear");
    pass.bind(screen.get());
    pass.clear(BGFX_CLEAR_COLOR, 0x000000ff, 1.0f, 0);
}

auto rendering_system::render_screen_base(const gfx::frame_buffer::ptr& output,
                                          const screen_layout& layout,
                                          const usize32_t& screen_size,
                                          scene& scn,
                                          const frame_times& times,
                                          const view_render_params& view) -> gfx::frame_buffer::ptr
{
    if(const entt::handle base = layout.base.entity)
    {
        auto& camera_comp = base.get<camera_component>();
        camera_comp.set_viewport_size(layout.base.rect.size());
        const auto image = render_camera_image(output, base, camera_comp, scn, times, view);
        if(output || layout.overlays.empty())
        {
            return image;
        }
        // The cameras over it draw into a copy: its output stays its own image, which the editor previews.
        const auto screen = acquire_screen(screen_size);
        camera_comp.get_pipeline_data().get_pipeline()->copy_to_screen(camera_comp.get_render_view(),
                                                                       image,
                                                                       screen,
                                                                       layout.base.rect,
                                                                       false);
        return screen;
    }
    const auto screen = output ? output : acquire_screen(screen_size);
    clear_screen(screen);
    return screen;
}

void rendering_system::render_screen_overlay(const gfx::frame_buffer::ptr& screen,
                                             const placed_camera& overlay,
                                             scene& scn,
                                             const frame_times& times,
                                             const view_render_params& view)
{
    APP_SCOPE_PERF("Rendering/Render Screen Overlay Camera");
    auto& camera_comp = overlay.entity.get<camera_component>();
    // The image fills the rect it is copied into.
    camera_comp.set_viewport_size(overlay.rect.size());
    const auto image = render_camera_image({}, overlay.entity, camera_comp, scn, times, view);
    camera_comp.get_pipeline_data().get_pipeline()->copy_to_screen(camera_comp.get_render_view(),
                                                                   image,
                                                                   screen,
                                                                   overlay.rect,
                                                                   overlay.see_through);
}

auto rendering_system::render_screen(const gfx::frame_buffer::ptr& output,
                                     scene& scn,
                                     const frame_times& times,
                                     const view_render_params& view) -> gfx::frame_buffer::ptr
{
    const auto screen_size = output ? output->get_size() : game_view_size_;
    const auto layout = make_screen_layout(scn, screen_size);
    // The UI takes its input first, so what renders this frame shows the frame's hover and clicks.
    update_ui(scn, layout, screen_size, times, view);
    // Cameras with a Target render before the screen's, which then show their images of this frame.
    render_target_cameras(scn, times, view);
    // The screen image is kept while no camera covers the whole screen, and aged out otherwise.
    screen_view_.release_unused(gfx::get_render_frame());
    if(layout.empty())
    {
        return {};
    }
    const auto screen = render_screen_base(output, layout, screen_size, scn, times, view);
    for(const auto& overlay : layout.overlays)
    {
        render_screen_overlay(screen, overlay, scn, times, view);
    }
    draw_screen_ui(screen, scn, times, view);
    return screen;
}

auto rendering_system::render_scene(scene& scn, const frame_times& times, const view_render_params& view) -> gfx::frame_buffer::ptr
{
    APP_SCOPE_PERF("Rendering/Render Scene");
    return render_screen({}, scn, times, view);
}

void rendering_system::render_scene(const gfx::frame_buffer::ptr& output,
                                    entt::handle camera_ent,
                                    camera_component& camera_comp,
                                    scene& scn,
                                    const frame_times& times,
                                    const view_render_params& view)
{
    APP_SCOPE_PERF("Rendering/Render Scene");
    render_camera(output, camera_ent, camera_comp, scn, times, view);
}

auto rendering_system::render_scene(const gfx::frame_buffer::ptr& output, scene& scn, const frame_times& times) -> bool
{
    APP_SCOPE_PERF("Rendering/Render Scene");
    return render_screen(output, scn, times, {}) != nullptr;
}

void rendering_system::render_debug(entt::handle camera_entity, const scene& scn, const view_render_params& view)
{
    if(!view.draws_debug_shapes)
    {
        return;
    }
    auto& camera_comp = camera_entity.get<camera_component>();
    debug_draw_renderer_.draw(debug_draws_, &scn, camera_comp.get_camera(), camera_comp.get_render_view());
}

void rendering_system::set_game_view_size(const usize32_t& size)
{
    game_view_size_ = size;
}

void rendering_system::apply_game_view_size(scene& scn, const usize32_t& size)
{
    set_game_view_size(size);
    scn.registry->view<camera_component>().each(
        [&](auto e, auto&& camera_comp)
        {
            camera_comp.set_viewport_size(get_camera_view_size(camera_comp, size));
        });
}

auto get_camera_view_size(const camera_component& camera_comp, const usize32_t& screen_size) -> usize32_t
{
    // A camera with a Target sees at its texture's size; until the texture loads, at the screen's.
    if(camera_comp.has_target())
    {
        const auto texture = camera_comp.get_target_texture();
        return texture ? texture->get_size() : screen_size;
    }
    // A rect without pixels draws nothing; its camera keeps a pixel so its projection stays whole.
    const auto rect = camera_comp.get_screen_rect(screen_size);
    return {std::max(rect.width(), 1u), std::max(rect.height(), 1u)};
}

auto rendering_system::get_game_view_size() const -> const usize32_t&
{
    return game_view_size_;
}

void rendering_system::set_game_view_device(const hpp::optional<game_view_device>& device)
{
    game_view_device_ = device;
}

auto rendering_system::get_game_view_device() const -> const hpp::optional<game_view_device>&
{
    return game_view_device_;
}


} // namespace unravel
