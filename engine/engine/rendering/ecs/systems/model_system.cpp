#include "model_system.h"
#include <engine/ecs/components/transform_component.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/model_render_records.h>

#include <engine/ecs/ecs.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/play_mode.h>
#include <engine/profiler/profiler.h>

#include <logging/logging.h>

#include <concurrency/parallel.h>

#include <algorithm>
#include <vector>

namespace unravel
{

namespace
{
/// Frames a view can go unrendered before a model forgets its LOD state there (2 seconds at 60 fps).
constexpr uint64_t STALE_LOD_DATA_FRAMES = 120;

/// Frames between two looks of a model for such views, each model at its own turn: the states only take memory until then.
constexpr uint64_t STALE_LOD_CHECK_INTERVAL = 32;

/// Fewest models whose check for pending work is split across the frame pool: for fewer, waking the pool costs more
/// than the check.
constexpr size_t MIN_PARALLEL_PENDING_CHECKS = 1536;

/// Destroys the node entities only a previous mesh of each of @p models used.
void destroy_stale_armature_entities(scene& scn, const std::vector<entt::entity>& models)
{
    // Collected first: destroying a node subtree can remove model components of the list.
    std::vector<entt::handle> stale;
    for(const auto entity : models)
    {
        const auto taken = scn.registry->get<model_component>(entity).take_stale_armature_entities();
        stale.insert(stale.end(), taken.begin(), taken.end());
    }
    for(auto& entity : stale)
    {
        if(entity.valid())
        {
            scene::destroy_entity(entity);
        }
    }
}

/// The frustums of the scene's active cameras this frame, copied: they resolve lazily, so tasks read the copies.
auto copy_camera_frustums(scene& scn) -> std::vector<math::frustum>
{
    std::vector<math::frustum> view_frustums;
    scn.registry->view<camera_component, active_component>().each(
        [&](auto /*camera_entity*/, auto&& camera_comp, auto&& /*active*/)
        {
            view_frustums.emplace_back(camera_comp.get_camera().get_frustum());
        });
    return view_frustums;
}

/// Whether @p bounds is in any of @p view_frustums: a model that no view used last frame is entering one.
auto is_in_any_view(const std::vector<math::frustum>& view_frustums, const math::bbox& bounds) -> bool
{
    return std::any_of(view_frustums.begin(),
                       view_frustums.end(),
                       [&](const math::frustum& frustum)
                       {
                           return frustum.test_aabb(bounds);
                       });
}
} // namespace

auto model_system::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    auto& ev = ctx.get_cached<events>();

    ev.on_play_begin.connect(sentinel_, 1000, this, &model_system::on_play_begin);

    return true;
}

auto model_system::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    return true;
}

void model_system::on_play_begin(rtti::context& ctx)
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    auto& ec = ctx.get_cached<ecs>();
    auto& scn = ec.get_scene();

    constexpr bool recreate_armature = true;
    const auto view = scn.registry->view<model_component>();
    for(const auto entity : view)
    {
        view.get<model_component>(entity).init(recreate_armature);
    }
}

void model_system::on_frame_update(scene& scn, const frame_times& times)
{
    APP_SCOPE_PERF("Model/System Update");

    // A running game records nothing for undo, so a script's mesh change drops the old mesh's
    // nodes at once. In edit mode they are removed inside the change's undo step.
    const bool destroys_stale_nodes = engine::context().get_cached<play_mode>().is_active();

    // Every model is asked, as nothing announces that a mesh loaded or changed. What the few that need something get
    // creates and destroys entities, so it runs after, one model at a time.
    auto& registry = *scn.registry;
    const auto view = registry.view<model_component>();
    const auto pending_models = poolstl::pick_entities_par(
        registry.storage<model_component>().size() >= MIN_PARALLEL_PENDING_CHECKS,
        view,
        [&](entt::entity entity)
        {
            const auto& model_comp = view.get<model_component>(entity);
            return (registry.all_of<active_component>(entity) && model_comp.needs_init()) ||
                   (destroys_stale_nodes && model_comp.has_stale_armature_entities());
        });
    constexpr bool recreate_armature = false;
    for(const auto entity : pending_models)
    {
        if(registry.all_of<active_component>(entity))
        {
            registry.get<model_component>(entity).init(recreate_armature);
        }
    }
    if(destroys_stale_nodes)
    {
        // The models just initialized are among them: that is when a mesh change's old nodes become stale.
        destroy_stale_armature_entities(scn, pending_models);
    }
}

auto model_system::on_frame_before_render(scene& scn, const frame_times& times) -> std::vector<entt::entity>
{
    APP_SCOPE_PERF("Model/System Before Render");
    static const std::string thread_name = "Model/Pool Thread";
    auto view = scn.registry->view<transform_component, model_component, active_component>();

    auto frame = gfx::get_render_frame();

    // Retires the cached shadow caster lists when a STATIC caster changed. Only written on a
    // change, so the common frame never touches it; relaxed because the single bump below is
    // what publishes the result, after the pool has joined.
    std::atomic<bool> static_casters_changed{false};
    // Models that share an ancestor (a sword under a character's hand bone, props under one
    // group) would resolve it lazily from several tasks at once; resolve those chains first.
    for(const auto entity : view)
    {
        view.get<transform_component>(entity).resolve_shared_ancestors();
    }
    // The cameras that render this frame, copied here for the tasks to read.
    const auto view_frustums = copy_camera_frustums(scn);
    // What the views and the lights cull and draw from this frame: each task leaves its model's records behind.
    auto& records = model_render_records::begin_pass(*scn.registry);
    // Each task works with one model's hierarchy and only reads the ancestors resolved above.
    // Over the view's leading pool, not its iterator: an entt view iterator is forward-only and
    // poolstl re-walks it once per chunk (see for_each_entity_par).
    // The walk knows every model's weights and bounds, so it also picks the models the morph deform pass writes.
    auto morph_models = poolstl::pick_entities_par(true,
                  view,
                  [&](entt::entity entity)
                  {
                      APP_SCOPE_PERF_THREAD("Model/Skinning/Update Armature & World Bounds","Pool Thread");
                      // This is needed as we call .get on the model inside the update_armature
                      tpp::this_thread::register_this_thread(thread_name, true);

                      auto& model_comp = view.get<model_component>(entity);

                      if((frame + entt::to_entity(entity)) % STALE_LOD_CHECK_INTERVAL == 0)
                      {
                          model_comp.cleanup_stale_lod_data(frame, STALE_LOD_DATA_FRAMES);
                      }

                      // The overrides set since the last frame reach the materials this model draws with. Here,
                      // in the model's own task, so the passes below only read them.
                      model_comp.update_material_instances();

                      if(model_comp.is_newly_created())
                      {
                          model_comp.set_last_render_frame(frame);
                      }
                      records.hand_over_mark(entity, model_comp);

                      auto& transform_comp = view.get<transform_component>(entity);

                      // The transform's render change slot: where the model is, its own move or
                      // a parent's. Velocity (motion vector) state promotes the previous-frame
                      // snapshot BEFORE update_armature overwrites the pose caches (they still
                      // hold last frame's values here). The call is frame-stamped internally and
                      // no-ops entirely while no pipeline requests velocity recording.
                      const bool is_moved = transform_comp.is_dirty(dirty_ids::render_change);
                      transform_comp.set_dirty(dirty_ids::render_change, false);
                      model_comp.record_velocity_state(frame,
                                                       transform_comp.get_transform_global().get_matrix(),
                                                       is_moved);

                      // Refresh pose-derived render data (submesh/bone poses, cached proxy
                      // bounds, skinning palettes) before world bounds are computed.
                      // update_armature early-outs when no armature transform changed, and when
                      // no view used the model recently (its gate); the world bounds then come
                      // from the conservative culling box.
                      bool is_pose_changed = model_comp.update_armature();
                      if(is_moved)
                      {
                          model_comp.follow_owner_mirror(transform_comp.get_transform_global().get_matrix());
                      }
                      model_comp.update_world_bounds(transform_comp.get_transform_global());
                      // That box says a model that moved while gated is back in a camera's view: draw it in
                      // its current pose this frame, not the one it left the view with. Once per entry, and
                      // never for a model that did not move, so an undrawn crowd keeps the gate's saving.
                      if(model_comp.track_stale_pose(is_moved) &&
                         model_comp.take_stale_view_entry(is_in_any_view(view_frustums, model_comp.get_world_bounds())))
                      {
                          model_comp.mark_pose_dirty();
                          is_pose_changed = model_comp.update_armature() || is_pose_changed;
                          model_comp.update_world_bounds(transform_comp.get_transform_global());
                      }
                      // Node/bone animation moves submeshes without touching the owner
                      // transform; a refresh that changed the pose is motion evidence.
                      model_comp.mark_motion(is_pose_changed);

                      // When each aspect of the model last changed, for every system that keeps
                      // what it rendered (render_interest).
                      const render_change::mask changes = (is_moved ? render_change::placement : render_change::none) |
                                                          (is_pose_changed ? render_change::pose : render_change::none);
                      model_comp.update_change_stamps(frame, changes);

                      // AFTER update_world_bounds: a bounds change it just published has to be
                      // seen this frame, not next. The model slot says its bounds moved or a
                      // setter touched it.
                      const bool are_bounds_changed = model_comp.is_dirty(dirty_ids::render_change);
                      model_comp.set_dirty(dirty_ids::render_change, false);

                      // Dynamic casters are re-read every frame by the shadow pass, so only a
                      // static one can invalidate the cache. A model that STOPPED being a
                      // static caster bumped the revision through model_component::touch().
                      if((is_moved || are_bounds_changed) && model_comp.is_static() && model_comp.casts_shadow())
                      {
                          static_casters_changed.store(true, std::memory_order_relaxed);
                      }
                      records.write(entity, transform_comp, model_comp);
                      // One that no view drew last frame (off screen and outside every shadow) keeps its last shape,
                      // unless it comes into a camera's view: it takes its shape then, as skinning takes its pose.
                      return model_comp.needs_morph_deform() &&
                             (model_comp.was_used_last_frame() || is_in_any_view(view_frustums, model_comp.get_world_bounds()));
                  });

    if(static_casters_changed.load(std::memory_order_relaxed))
    {
        bump_shadow_caster_revision(*scn.registry, entt::null);
    }
    records.finish_pass();
    return morph_models;
}

void model_system::on_play_begin(hpp::span<const entt::handle> entities, delta_t dt)
{
    for(auto entity : entities)
    {
        if(auto model_comp = entity.try_get<model_component>())
        {
            model_comp->init_armature(false);

            auto& transform_comp = entity.get<transform_component>();

            model_comp->update_world_bounds(transform_comp.get_transform_global());
        }
    }
}

} // namespace unravel
