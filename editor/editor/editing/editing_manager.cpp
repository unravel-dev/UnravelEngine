#include "editing_manager.h"
#include "animation_preview.h"
#include "authoring_root.h"
#include "base/basetypes.hpp"
#include "engine/profiler/profiler.h"
#include "imgui/imgui.h"
#include "logging/logging.h"
#include "simulation/simulation.h"
#include <algorithm>
#include <chrono>
#include <set>
#include <unordered_set>
#include <utility>
#include <hpp/string_view.hpp>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/prefab_component.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/scripting/ecs/components/script_component.h>

#include <engine/ecs/ecs.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/play_mode.h>
#include <engine/settings/settings.h>
#include <engine/defaults/defaults.h>
#include <engine/meta/ecs/entity.hpp>

#include <engine/assets/asset_dependency_graph.h>
#include <serialization/document_convert.h>
#include <engine/assets/asset_manager.h>
#include <editor/editing/editor_actions.h>
#include <editor/events.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspectors.h>
#include <editor/system/project_manager.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <imgui_widgets/gizmo.h>
#include <editor/imgui/integration/imgui_notify.h>
#include <editor/imgui/integration/imgui_messagebox.h>

#include <filedialog/filedialog.h>

namespace unravel
{

namespace
{
    /// Ahead of every system's play-begin handler (model_system runs at 1000). With the splash screen on, the game
    /// scene is loaded in on_play_begin, and the systems must set up that scene, as they do without the splash.
    constexpr int PLAY_BEGIN_PRIORITY = 2000;

    /// What a forced update outside the engine loop advances: one 60 Hz frame on every clock.
    constexpr frame_times FORCED_UPDATE_TIMES = frame_times::make_uniform(delta_t(0.016667f));

    /// Reload script domains after scenes have been unloaded via unload_scenes_scripting.
    /// App domain always reloads; engine domain follows editor scripting settings.
    void reload_script_domains(rtti::context& ctx, script_system& scripting, bool recompile)
    {
        const bool reload_engine =
            ctx.has<project_manager>() &&
            ctx.get_cached<project_manager>().get_editor_settings().scripting.reload_engine_domain;

        scripting.unload_app_domain();
        if(reload_engine)
        {
            scripting.unload_engine_domain();
            scripting.load_engine_domain(ctx, recompile);
        }
        scripting.load_app_domain(ctx, recompile);
    }

    auto contains_object(const std::vector<entt::meta_any>& objects, const entt::meta_any& object) -> bool
    {
        return std::find(objects.begin(), objects.end(), object) != objects.end();
    }

    struct merge_session
    {
        uint64_t epoch = 1;       // increments on boundaries (press/release/focus loss)
        bool     down_prev = false;

        auto is_active() const -> bool
        {
            return ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::IsAnyItemActive();
        }
    
        void tick()
        {
            const bool down = is_active();
    

            if(!ImGui::IsAnyItemActive())
            {
                // Bump the epoch on any boundary so new actions won't merge with the previous batch.
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || 
                    ImGui::GetIO().AppFocusLost)
                {
                    ++epoch;
                }

                if(ImGui::IsMouseReleased(ImGuiMouseButton_Left))
                {
                    ++epoch;

                }
            }
           
    
            down_prev = down;
        }
    
        // Current merge key to stamp onto actions created this frame.
        // 0 means "not mergeable".
        auto current_merge_key() const -> uint64_t
        {
            return epoch;
        }
    };

    static merge_session session;
}

auto editing_manager::init(rtti::context& ctx) -> bool
{
    auto& ev = ctx.get_cached<events>();

    ev.on_play_before_begin.connect(sentinel_, 1000, this, &editing_manager::on_play_before_begin);
    ev.on_play_begin.connect(sentinel_, PLAY_BEGIN_PRIORITY, this, &editing_manager::on_play_begin);
    ev.on_play_after_end.connect(sentinel_, -1000, this, &editing_manager::on_play_after_end);
    ev.on_frame_update.connect(sentinel_, frame_update_priority::editing, this, &editing_manager::on_frame_update);
    ev.on_frame_update.connect(sentinel_,
                               frame_update_priority::script_gizmos,
                               this,
                               &editing_manager::on_frame_run_script_hooks);
    ev.on_script_recompile.connect(sentinel_, 1000, this, &editing_manager::on_script_recompile);
    ev.on_graphics_device_lost.connect(sentinel_, 0, this, &editing_manager::on_graphics_device_lost);

    // The editor shows what scripts draw with Gizmos; the player keeps the list off and stores nothing.
    ctx.get_cached<rendering_system>().get_debug_draws().set_enabled(true);
    // The editor runs the scripts' OnValidate on what loads; the player marks nothing.
    script_system::set_validation_enabled(true);

    return true;
}

auto editing_manager::deinit(rtti::context& ctx) -> bool
{
    unselect();
    unfocus();
    return true;
}

void editing_manager::on_play_before_begin(rtti::context& ctx)
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    waiting_for_compilation_before_play_ = true;

    push_undo_stack_enabled(false);  
    auto& scripting = ctx.get_cached<script_system>();

    {
        scripting.wait_for_jobs_to_finish(ctx);
        on_frame_update(ctx, FORCED_UPDATE_TIMES);
    }


    // Play starts from the scene; prefab-mode edits are saved rather than dropped (a prompt
    // cannot stop this path, which continues synchronously). No-op when nothing was edited.
    exit_prefab_mode(ctx, save_option::yes);
    has_unsaved_changes_before_play_ = has_unsaved_changes_;
    undo_stack.clear();
    pending_actions.clear();

    save_selection(ctx);

    clear(false);

    const auto& scenes = scene::get_all_scenes();
    {
        // APPLOG_TRACE_PERF_NAMED(std::chrono::milliseconds, "save_checkpoints");
        caches_.clear();
        for(auto scn : scenes)
        {
            save_checkpoint(ctx, *scn);
        }
    }


    // Unload scenes BEFORE unloading domains to prevent script_component destructors
    // from trying to free GC handles from the old domain
    unload_scenes_scripting(scenes);

    {
        scripting.wait_for_jobs_to_finish(ctx);
        on_frame_update(ctx, FORCED_UPDATE_TIMES);
    }

    reload_script_domains(ctx, scripting, true);

    const bool defer_game_scene = ctx.has<settings>() && ctx.get<settings>().splash.enabled;

    {
        // APPLOG_TRACE_PERF_NAMED(std::chrono::milliseconds, "load_checkpoints");

        for(auto scn : scenes)
        {
            if(defer_game_scene && scn->tag == "game")
            {
                continue;
            }
            load_checkpoint(ctx, *scn, true);
        }
    }

    pop_undo_stack_enabled();

    waiting_for_compilation_before_play_ = false;

}

void editing_manager::on_play_begin(rtti::context& ctx)
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    if(!ctx.has<settings>() || !ctx.get<settings>().splash.enabled)
    {
        return;
    }

    for(auto scn : scene::get_all_scenes())
    {
        if(scn->tag == "game" && caches_.contains(scn))
        {
            load_checkpoint(ctx, *scn, true);
            break;
        }
    }
}

void editing_manager::on_graphics_device_lost(rtti::context& ctx)
{
    editor_actions::recover_from_lost_device(ctx);
}

void editing_manager::on_play_after_end(rtti::context& ctx)
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    push_undo_stack_enabled(false);  

    unselect();

    auto& scripting = ctx.get_cached<script_system>();
    {
        scripting.wait_for_jobs_to_finish(ctx);
        on_frame_update(ctx, FORCED_UPDATE_TIMES);
    }
    
    undo_stack.clear();
    pending_actions.clear();

    
    clear(false);


    const auto& scenes = scene::get_all_scenes();
    for(auto scn : scenes)
    {
        // GAME scene is not saved. Any changes to it during play will be lost.
        if(scn->tag == "game")
        {
            continue;
        }

        save_checkpoint(ctx, *scn);
    }

    // Unload scenes BEFORE unloading domains to prevent script_component destructors
    // from trying to free GC handles from the old domain
    unload_scenes_scripting(scenes);

    {
        scripting.wait_for_jobs_to_finish(ctx);
        on_frame_update(ctx, FORCED_UPDATE_TIMES);
    }

    reload_script_domains(ctx, scripting, false);

    for(auto scn : scenes)
    {
        load_checkpoint(ctx, *scn, true);

        sync_prefab_instances(ctx, scn);

    }
    has_unsaved_changes_ = has_unsaved_changes_before_play_;

    pop_undo_stack_enabled();

    caches_.clear();

    ctx.get_cached<simulation>().set_time_scale(1.0f);
}

void editing_manager::on_script_recompile(rtti::context& ctx, const std::string& protocol, uint64_t version)
{
    // The scenes hold the engine's and the app's script types only: the editor's libraries reload on their own
    // (editor_script_system).
    if(protocol != "engine" && protocol != "app")
    {
        return;
    }
    // The scenes come back from their checkpoints as they were, unsaved flag included (clear(false)):
    // a recompile is not an edit.
    queue_action<untracked_editor_state_action_t>("Script Recompile", [&]() {
        if(waiting_for_compilation_before_play_)
        {
            return;
        }
        undo_stack.clear();

        save_selection(ctx);

        
        push_undo_stack_enabled(false);  

        clear(false);

        const auto& scenes = scene::get_all_scenes();
        caches_.clear();
        for(auto scn : scenes)
        {
            save_checkpoint(ctx, *scn);
        }

        // Unload scenes BEFORE unloading domains to prevent script_component destructors
        // from trying to free GC handles from the old domain
        unload_scenes_scripting(scenes);

        auto& scripting = ctx.get_cached<script_system>();
        reload_script_domains(ctx, scripting, false);

        for(auto scn : scenes)
        {
            load_checkpoint(ctx, *scn, true);
        }

        caches_.clear();
        pop_undo_stack_enabled();
    });
}

void editing_manager::save_selection(rtti::context& ctx)
{
    selection_cache_ = {};
    for(auto sel : try_get_selections_as<entt::handle>())
    {
        if(sel)
        {
            if(sel->valid())
            {
                auto& id_comp = sel->get_or_emplace<id_component>();
                id_comp.generate_if_nil();
                selection_cache_.uids.emplace_back(id_comp.id);
            }
            unselect(*sel);
        }
    }
}

void editing_manager::save_checkpoint(rtti::context& ctx, scene& scn)
{

    auto& cache = caches_[&scn];
    // The checkpoint is what the scene reloads from, so a previewed pose in it would stay for good.
    animation_entity_preview::stop_all();
    cache.cache = {};
    cache.cache_source = scn.source;
    // first save scene
    // APPLOG_TRACE_PERF_NAMED(std::chrono::milliseconds, "save_to_stream");

    // An in-memory snapshot that load_checkpoint reads back and then drops. Nobody sees
    // it, and it is written on play start, play stop and every script recompile: a binary document.
    serialization::scoped_output_format binary(serialization::output_format::binary);
    save_to_stream(cache.cache, scn);
}

void editing_manager::load_checkpoint(rtti::context& ctx, scene& scn, bool recover_selection)
{
    auto& cache = caches_[&scn];

    // APPLOG_TRACE("load_checkpoint {}", scn.tag);
    // clear scene
    scn.unload();

    {
        // APPLOG_TRACE_PERF_NAMED(std::chrono::milliseconds, "load_from_stream");
        if(!load_from_stream(cache.cache, scn))
        {
            APPLOG_ERROR("The scene saved before play could not be read back, so the scene is left empty.");
        }
    }

    scn.source = cache.cache_source;

    std::vector<entt::handle> entities;

    {
        // APPLOG_TRACE_PERF_NAMED(std::chrono::milliseconds, "load_checkpoint_selection");

        scn.registry->view<id_component>().each(
            [&](auto e, auto&& comp)
            {
                auto uid = comp.id;
                if(std::find(selection_cache_.uids.begin(), selection_cache_.uids.end(), uid) != selection_cache_.uids.end())
                {
                    entities.emplace_back(scn.create_handle(e));
                }
            });
    
        for(auto entity : entities)
        {
            if(recover_selection)
            {
                select(entity, select_mode::shift);
            }
        }
    }
 

    {
        // APPLOG_TRACE_PERF_NAMED(std::chrono::milliseconds, "load_checkpoint_update");
        auto& rpath = ctx.get_cached<rendering_system>();
        rpath.on_frame_update(scn, FORCED_UPDATE_TIMES);
        rpath.on_frame_before_render(scn, FORCED_UPDATE_TIMES);
    }
}

void editing_manager::on_prefab_updated(const asset_handle<prefab>& pfb)
{
    auto& ctx = engine::context();
    auto& ec = ctx.get_cached<ecs>();
    auto& ev = ctx.get_cached<events>();

    auto& play = ctx.get_cached<play_mode>();
    if(play.is_active())
    {
        return;
    }


    const auto& scenes = scene::get_all_scenes();
    for(auto scn : scenes)
    {

        std::vector<entt::handle> affected_entities;
        scn->registry->view<prefab_component>().each(
            [&](auto e, auto&& prefab_comp)
            {
                auto entity = scn->create_handle(e);
                if(prefab_comp.source == pfb)
                {
                    affected_entities.emplace_back(entity);
                }
            });

        for(auto& entity : affected_entities)
        {
            sync_prefab_entity(ctx, entity, pfb);    
        }
    }

    // After those syncs, which run queued too. It edits other prefab files, not the scene.
    queue_action<untracked_editor_state_action_t>("Prune Stale Prefab Statements",
                 [this, &ctx, pfb]()
                 {
                     prune_stale_statements_in_dependents(ctx, pfb);
                 });
}

namespace
{
/// Whether a prefab document holds a statement about a whole component - the only kind that goes
/// stale: a component_path text without a '/'. A walk over the buffer, much cheaper than loading the
/// document to find out.
auto has_whole_component_statement(const prefab& document) -> bool
{
    bool found = false;
    const auto& buffer = document.buffer.data;
    serialization::walk_document(buffer.data(),
                                 buffer.size(),
                                 [&](const char* name, const auto& value, size_t)
                                 {
                                     if(name == nullptr || hpp::string_view(name) != "component_path" ||
                                        value.type != serialization::tagged::value_type::string)
                                     {
                                         return true;
                                     }
                                     found = serialization::tagged::reader::bytes_of(value).find('/') ==
                                             hpp::string_view::npos;
                                     return !found;
                                 });
    return found;
}
} // namespace

void editing_manager::prune_stale_statements_in_dependents(rtti::context& ctx, const asset_handle<prefab>& changed)
{
    auto& am = ctx.get_cached<asset_manager>();

    // Every loaded prefab, read once: what it nests, and whether it could hold a stale statement.
    // Peeked, never loaded: one that is not loaded is read fresh - and pruned by its replays -
    // when it is next used.
    struct candidate
    {
        asset_handle<prefab> handle;
        std::vector<hpp::uuid> references;
        bool has_whole_statement{};
    };
    std::vector<candidate> candidates;
    for(const auto& handle : am.get_assets<prefab>())
    {
        if(const auto loaded = handle.peek(); loaded && handle.uid() != changed.uid())
        {
            candidates.push_back({handle, asset_deps::get_referenced_uids(*loaded), has_whole_component_statement(*loaded)});
        }
    }

    // Those that nest `changed`, directly or through others.
    std::set<hpp::uuid> nesting{changed.uid()};
    std::vector<asset_handle<prefab>> dependents;
    for(bool grew = true; grew;)
    {
        grew = false;
        for(const auto& entry : candidates)
        {
            if(nesting.contains(entry.handle.uid()))
            {
                continue;
            }
            const bool nests = std::any_of(entry.references.begin(),
                                           entry.references.end(),
                                           [&](const hpp::uuid& uid)
                                           {
                                               return nesting.contains(uid);
                                           });
            if(nests)
            {
                nesting.insert(entry.handle.uid());
                grew = true;
                if(entry.has_whole_statement)
                {
                    dependents.push_back(entry.handle);
                }
            }
        }
    }

    for(const auto& dependent : dependents)
    {
        if(is_prefab_mode() && dependent == edited_prefab)
        {
            continue;
        }
        scene scratch{"stale_statement_check"};
        const auto dropped_before = get_dropped_stale_statement_count();
        auto root = scratch.instantiate(dependent);
        if(root && get_dropped_stale_statement_count() > dropped_before)
        {
            APPLOG_INFO("Dropping statements in {} about content {} no longer has", dependent.id(), changed.id());
            editor_actions::save_prefab_file(ctx, dependent.id(), root);
        }
        scratch.unload();
    }
}

void editing_manager::sync_prefab_entity(rtti::context& ctx, entt::handle entity, const asset_handle<prefab>& pfb)
{
    // The one funnel every editor-side sync goes through, so this is where the authoring root
    // is kept out. It is upstream of its file: a replay can only restore what was last saved,
    // which undoes any revert made since, and it re-labels the root's own authoring on its
    // nested instances as "inherited from the containing prefab". Both are the file flowing
    // the wrong way.
    if(is_authoring_root(entity))
    {
        return;
    }

    // Not a scene edit: it replays the prefab file over its instance, which loading the scene does as well, so a
    // scene that was just opened or a prefab saved elsewhere leaves no unsaved work in the scene.
    queue_action<untracked_editor_state_action_t>("Sync Prefab Entity",
        [&ctx, entity, pfb]() mutable
    {
        auto& play = ctx.get_cached<play_mode>();
        if(play.is_active())
        {
            return;
        }

        if(!entity.valid() || !pfb.is_valid())
        {
            return;
        }

        // The sync itself lives in the engine. It is the version that knows about nesting:
        // it snapshots each nested instance's locally-made overrides and removals before the
        // replay and puts them back after, filters the document's snapshot of a nested
        // instance through that instance's override set, and copies the prefab_component
        // rather than holding a reference across a load that adds and removes them (the pool
        // swap-and-pops). The editor used to keep its own pre-nesting copy of this dance,
        // which replayed stale snapshots over live nested instances.
        if(auto* prefab_comp = entity.try_get<prefab_component>())
        {
            prefab_comp->source = pfb;
        }

        sync_prefab_instance(entity);
    });
}

namespace
{
/// The instance root furthest up from `entity`, `entity` itself included; null when it is
/// neither an instance nor inside one.
auto find_outermost_instance(entt::handle entity) -> entt::handle
{
    if(!entity)
    {
        return {};
    }

    entt::handle outermost = entity.all_of<prefab_component>() ? entity : entt::handle{};
    const auto* trans_comp = entity.try_get<transform_component>();
    auto current = trans_comp != nullptr ? trans_comp->get_parent() : entt::handle{};
    while(current)
    {
        if(current.all_of<prefab_component>())
        {
            outermost = current;
        }
        const auto* parent_trans = current.try_get<transform_component>();
        current = parent_trans != nullptr ? parent_trans->get_parent() : entt::handle{};
    }
    return outermost;
}

/// The instance roots directly under `entity`, not descending into them.
void collect_direct_nested_instances(entt::handle entity, std::vector<entt::handle>& out)
{
    const auto* trans_comp = entity.try_get<transform_component>();
    if(trans_comp == nullptr)
    {
        return;
    }
    for(auto child : trans_comp->get_children())
    {
        if(child.all_of<prefab_component>())
        {
            out.push_back(child);
            continue;
        }
        collect_direct_nested_instances(child, out);
    }
}
} // namespace

void editing_manager::sync_after_override_change(rtti::context& ctx, entt::handle entity)
{
    auto outermost = find_outermost_instance(entity);

    if(outermost && !is_authoring_root(outermost))
    {
        if(const auto* prefab_comp = outermost.try_get<prefab_component>())
        {
            sync_prefab_entity(ctx, outermost, prefab_comp->source);
        }
        return;
    }

    // Under an authoring root, or under nothing at all. No document above to replay, so each
    // instance directly under it is brought back in line with its own prefab - their own
    // syncs cascade into anything nested further down.
    const auto base = outermost ? outermost : entity;
    std::vector<entt::handle> nested;
    collect_direct_nested_instances(base, nested);
    for(auto& instance : nested)
    {
        if(const auto* prefab_comp = instance.try_get<prefab_component>())
        {
            sync_prefab_entity(ctx, instance, prefab_comp->source);
        }
    }
}

void editing_manager::sync_prefab_instances(rtti::context& ctx, scene* scn)
{
    // Top-level instances only. An instance nested inside another is refreshed by its
    // container's sync - load_from_prefab_out cascades into everything nested - so syncing
    // it from here as well repeated the whole replay once per nesting level.
    scn->registry->view<prefab_component>().each(
    [&](auto e, auto&& comp)
    {
        auto owner = comp.get_owner();
        const auto* trans_comp = owner.template try_get<transform_component>();
        auto parent = trans_comp != nullptr ? trans_comp->get_parent() : entt::handle{};
        while(parent)
        {
            if(parent.template all_of<prefab_component>())
            {
                return;
            }
            const auto* parent_trans = parent.template try_get<transform_component>();
            parent = parent_trans != nullptr ? parent_trans->get_parent() : entt::handle{};
        }
        sync_prefab_entity(ctx, owner, comp.source);
    });
}

auto editing_manager::get_select_mode() const -> select_mode
{
    select_mode mode = select_mode::normal;

    if(ImGui::GetIO().KeyShift)
    {
        mode = select_mode::shift;
    }
    if(ImGui::GetIO().KeyCtrl)
    {
        mode = select_mode::ctrl;
    }

    return mode;
}

void editing_manager::on_frame_update(rtti::context& ctx, const frame_times& times)
{
    session.tick();

    execute_actions();

    // Editor timers run on real time: game time is scaled, and stands still while play is paused.
    if(focused_data.remaining_time > delta_t::zero())
    {
        focused_data.remaining_time -= times.real;
    }

    undo_stack.last_action_elapsed_time += times.real;

    if(focused_data.remaining_time <= delta_t::zero())
    {
        unfocus();
    }

    auto& play = ctx.get_cached<play_mode>();

    // Only evict assets if not playing
    if(!play.is_active())
    {
        using namespace std::chrono;
        static auto last_eviction = steady_clock::now();
        auto now = steady_clock::now();
        if(now - last_eviction > seconds(30))
        {
            auto& am = ctx.get_cached<asset_manager>();
            am.evict_unused_assets("app:/", seconds(60));
            last_eviction = now;
        }
    }
}
void editing_manager::focus(entt::meta_any object)
{
    focused_data.object = object;
    focused_data.remaining_time = delta_t(0.5f);
}

void editing_manager::focus_path(const fs::path& object)
{
    focused_data.focus_path = object;
}

void editing_manager::unselect(bool clear_selection_tools)
{
    const std::vector<entt::meta_any> old_selection = selection_data.objects;
    selection_data = {};

    if(clear_selection_tools)
    {
        ImGuizmo::Enable(false);
        ImGuizmo::Enable(true);
    }

    queue_selection_step("Unselect", old_selection, false);
}

void editing_manager::queue_selection_step(const std::string& name,
                                           const std::vector<entt::meta_any>& old_selection,
                                           bool is_select)
{
    if(selection_data.objects == old_selection)
    {
        return;
    }
    const undo_scope undo(this);
    queue_action(name, std::make_shared<selection_action_t>(this, old_selection, selection_data.objects, is_select));
}

auto editing_manager::is_object_selected(const entt::meta_any& object) const -> bool
{
    return object && contains_object(selection_data.objects, object);
}

void editing_manager::select_objects(const std::vector<entt::meta_any>& objects, const std::string& hint, bool is_added)
{
    if(objects.empty())
    {
        return;
    }
    const std::vector<entt::meta_any> old_selection = selection_data.objects;
    std::vector<entt::meta_any> selected;
    if(is_added)
    {
        // Those that are selected already move to the end, where the last one is the active one.
        std::copy_if(old_selection.begin(),
                     old_selection.end(),
                     std::back_inserter(selected),
                     [&](const entt::meta_any& object)
                     {
                         return object && !contains_object(objects, object);
                     });
    }
    selected.insert(selected.end(), objects.begin(), objects.end());
    selection_data.objects = std::move(selected);
    queue_selection_step("Select " + hint, old_selection, true);
}

void editing_manager::select_range(const std::vector<entt::meta_any>& shown, const entt::meta_any& clicked, bool is_added)
{
    auto anchor = is_object_selected(selection_data.anchor) ? selection_data.anchor : get_active_selection();
    if(!anchor || !contains_object(shown, anchor))
    {
        anchor = clicked;
    }
    selection_data.anchor = anchor;
    const auto from = std::find(shown.begin(), shown.end(), anchor);
    const auto to = std::find(shown.begin(), shown.end(), clicked);
    std::vector<entt::meta_any> range{clicked};
    if(to != shown.end())
    {
        range.assign(std::min(from, to), std::max(from, to) + 1);
        // The clicked one goes last: it becomes the active one.
        if(to < from)
        {
            std::reverse(range.begin(), range.end());
        }
    }
    select_objects(range, fmt::format("Range ({})", range.size()), is_added);
}

void editing_manager::select_within_step(const std::vector<entt::handle>& entities)
{
    std::vector<entt::meta_any> objects;
    std::copy_if(entities.begin(),
                 entities.end(),
                 std::back_inserter(objects),
                 [](const entt::handle& entity)
                 {
                     return bool(entity);
                 });
    if(objects.empty())
    {
        return;
    }
    restore_selection_impl(objects);
    focus(objects.back());
}

void editing_manager::forget_entities(const std::vector<entt::handle>& entities)
{
    std::unordered_set<entt::entity> destroyed;
    const entt::registry* registry = nullptr;
    for(const auto& entity : entities)
    {
        if(entity)
        {
            registry = entity.registry();
            destroyed.insert(entity.entity());
        }
    }
    const auto is_destroyed_with = [&](const entt::meta_any& object)
    {
        const auto* selected = object.try_cast<entt::handle>();
        auto entity = selected != nullptr && selected->registry() == registry ? *selected : entt::handle{};
        while(entity && !destroyed.contains(entity.entity()))
        {
            const auto* transform = entity.try_get<transform_component>();
            entity = transform != nullptr ? transform->get_parent() : entt::handle{};
        }
        return bool(entity);
    };
    std::erase_if(selection_data.objects, is_destroyed_with);
    sanity_check_selection_data();
    if(is_destroyed_with(focused_data.object))
    {
        unfocus();
    }
}

void editing_manager::unfocus()
{
    focused_data = {};
}

void editing_manager::enter_prefab_mode(rtti::context& ctx, const asset_handle<prefab>& prefab, bool auto_save)
{
    auto& play = ctx.get_cached<play_mode>();
    if(play.is_active())
    {
        return;
    }

    // Asked before anything of the open scene or prefab changes.
    if(const auto problem = editor_actions::find_newer_prefab_problem(prefab); !problem.empty())
    {
        APPLOG_ERROR("{}", problem);
        ImBox::ShowError("Prefab not opened", problem);
        return;
    }

    auto on_continue = [this,&ctx, prefab]()
    {
        // Store the prefab we're editing
        edited_prefab = prefab;
        current_mode = editing_mode::prefab;
        
        // Clear selection
        unselect();
        
        // Create a new scene for prefab editing if it doesn't exist
        prefab_scene.unload();

        // Set up a default 3D scene with lighting
        defaults::create_default_3d_scene_for_editing(ctx, prefab_scene);
        
        // Instantiate the prefab in our editing scene
        prefab_entity = prefab_scene.instantiate(prefab);
        prefab_has_unsaved_changes_ = false;

        // The edit root stays an instance of the prefab - prefab mode is a scene holding one
        // instance, and Save is Apply All - but it is an instance that is *upstream* of its
        // file: its live state is the file's next content. The tag is what keeps the two
        // instance behaviours that assume the opposite away from it - syncing against the
        // file (sync_prefab_entity) and recording its own content as overrides of the file
        // (find_prefab_root_entity). What the document states about its nested content is
        // adopted as the root's own local list, so it reads as the author's own work - not as
        // inherited - and a save folds it back into the file.
        if(prefab_entity)
        {
            prefab_entity.emplace<authoring_root_tag>();
            scene::adopt_document_statements(prefab_entity);
        }
        
        // Select the prefab entity
        if (prefab_entity)
        {
            select(prefab_entity);
        }
        
        APPLOG_INFO("Entered prefab editing mode for: {}", prefab.id());
    };

    if (is_prefab_mode())
    {
        // Already in prefab mode, check if we need to save changes
        if (edited_prefab != prefab)
        {
            auto on_save = [this,&ctx]() -> bool
            {
                return save_prefab_changes(ctx);
            };

            if(auto_save)
            {
                if(!on_save())
                {
                    return;
                }
            }
            else
            {
                prompt_save_changes(ctx, on_save, on_continue);
                return;
            }
        }
        else
        {
            select(prefab_entity);

            // Already editing this prefab, nothing to do
            return;
        }
    }

    on_continue();


}

auto editing_manager::prompt_save_changes(rtti::context& ctx, const std::function<bool()>& on_save, const std::function<void()>& on_continue) -> bool
{
    ImBox::ShowSaveConfirmation("Save prefab?",
        "Do you want to save the changes you made?",
        [&ctx, on_save, on_continue](ImBox::ModalResult result)
    {
        // A failed save keeps the prefab open, so its edits are not lost.
        if(result == ImBox::ModalResult::Save && !on_save())
        {
            return;
        }

        if(result != ImBox::ModalResult::Cancel)
        {
            on_continue();
        }
    });

    return true;
}

void editing_manager::exit_prefab_mode(rtti::context& ctx, save_option save_changes)
{
    if (!is_prefab_mode())
    {
        return;
    }
    // Nothing edited since entering or saving: neither a prompt nor a rewrite of the file.
    if(!prefab_has_unsaved_changes_ && save_changes != save_option::no)
    {
        save_changes = save_option::no;
    }
    
    auto on_save = [this,&ctx]() -> bool
    {
        return save_prefab_changes(ctx);
    };

    auto on_continue = [this, &ctx]()
    {
            // Reset state
        current_mode = editing_mode::scene;
        edited_prefab = {};
        prefab_entity = {};
        prefab_scene.unload();
        
        // Clear selection
        unselect();
        
        APPLOG_INFO("Exited prefab editing mode");
    };
    
    switch (save_changes)
    {
        case save_option::yes:
            if(on_save())
            {
                on_continue();
            }
            break;
            
        case save_option::no:
            on_continue();
            break;
            
        case save_option::prompt:
            prompt_save_changes(ctx, on_save, on_continue);
            break;
    }
    
    // if (should_save)
    // {
    //     save_prefab_changes(ctx);
    // }
    
    // // Reset state
    // current_mode = editing_mode::scene;
    // edited_prefab = {};
    // prefab_entity = {};
    // prefab_scene.unload();
    
    // // Clear selection
    // unselect();
    
    // APPLOG_INFO("Exited prefab editing mode");
}

auto editing_manager::save_prefab_changes(rtti::context& ctx) -> bool
{
    if (!is_prefab_mode() || !edited_prefab)
    {
        return false;
    }
    if (!prefab_entity || !prefab_entity.valid())
    {
        APPLOG_ERROR("Failed to save prefab {}: its root entity is gone", edited_prefab.id());
        ImGui::PushNotification(ImGuiToast(ImGuiToastType_Error, 1000,"Failed to save prefab."));
        return false;
    }
    auto prefab_path = fs::resolve_protocol(edited_prefab.id());
    animation_entity_preview::stop_all();
    if(!editor_actions::save_prefab_file(ctx, prefab_path, prefab_entity))
    {
        APPLOG_ERROR("Failed to write prefab {}", prefab_path.string());
        ImGui::PushNotification(ImGuiToast(ImGuiToastType_Error, 1000,"Failed to save prefab."));
        return false;
    }
    prefab_has_unsaved_changes_ = false;
    APPLOG_INFO("Saved changes to prefab: {}", edited_prefab.id());
    ImGui::PushNotification(ImGuiToast(ImGuiToastType_Success, 1000,"Prefab saved."));
    return true;
}


void editing_manager::on_frame_run_script_hooks(rtti::context& ctx, const frame_times& /*times*/)
{
    if(!ctx.has<script_system>())
    {
        return;
    }
    ctx.get_cached<script_system>().validate_marked_scripts();
    draw_script_gizmos(ctx);
}

void editing_manager::draw_script_gizmos(rtti::context& ctx)
{
    auto* scn = get_active_scene(ctx);
    if(scn == nullptr || !scn->registry || !ctx.has<script_system>())
    {
        return;
    }
    const bool is_shown = show_gizmos || show_game_view_gizmos;
    script_system::gizmo_draw_request request;
    request.all_objects = is_shown && gizmos.show_script_gizmos;
    request.selected_objects = is_shown && gizmos.show_script_gizmos_selected;
    request.edit_revision = edit_revision_;
    std::vector<entt::entity> selected;
    if(request.selected_objects)
    {
        for(const auto* handle : try_get_selections_as<entt::handle>())
        {
            if(handle->registry() == scn->registry.get())
            {
                selected.push_back(handle->entity());
            }
        }
    }
    request.selected = selected;
    ctx.get_cached<script_system>().draw_gizmos(*scn, request);
}

auto editing_manager::get_active_scene(rtti::context& ctx) -> scene*
{
    if (is_prefab_mode())
    {
        return &prefab_scene;
    }
 
    auto& ec = ctx.get_cached<ecs>();
    return &ec.get_scene();

}

void editing_manager::unload_scenes_scripting(const std::vector<scene*>& scenes)
{
    // Only clear script_components to free GC handles before domain unload
    // Don't unload entire scenes as that destroys rendering resources that
    // might still be referenced by the graphics system
    for(auto scn : scenes)
    {
        // Clear only script_components to free GC handles
        // The scenes will be properly unloaded in load_checkpoint
        scn->registry->clear<script_component>();
    }
}

void editing_manager::clear(bool clear_unsaved)
{
    // What follows is another scene, or none: what was worked out from the scene before is out of date.
    ++edit_revision_;
    if(clear_unsaved)
    {
        clear_unsaved_changes();
    }
    unselect();
    unfocus();

    // Clear pending actions and undo/redo stack
    pending_actions.clear();
    undo_stack.clear();

    // If in prefab mode, exit it
    if (is_prefab_mode())
    {
        // Saved rather than dropped; no-op when nothing was edited.
        auto& ctx = engine::context();
        exit_prefab_mode(ctx, save_option::yes);
    }

    // Reset prefab editing mode and clean up all references
    current_mode = editing_mode::scene;
    edited_prefab = {};
    prefab_entity = {};
    
}


void editing_manager::do_action(const std::string& name, const std::function<void()>& action)
{
    editing_manager::do_action<untracked_action_t>(name, action);
}

void editing_manager::do_action(const std::string& name, const std::function<void()>& do_action, const std::function<void()>& undo_action)
{
    editing_manager::do_action<tracked_lambda_action_t>(name, do_action, undo_action);
}

void editing_manager::do_action(const std::string& name, std::shared_ptr<editing_action_t> action)
{
    add_action(name, action, true);
}

void editing_manager::queue_action(const std::string& name, const std::function<void()>& action)
{
    editing_manager::queue_action<untracked_action_t>(name, action);
}

void editing_manager::queue_action(const std::string& name, const std::function<void()>& do_action, const std::function<void()>& undo_action)
{
    editing_manager::queue_action<tracked_lambda_action_t>(name, do_action, undo_action);
}

void editing_manager::break_undo_merge()
{
    ++session.epoch;
}

void editing_manager::queue_action(const std::string& name, std::shared_ptr<editing_action_t> action)
{
    add_action(name, action, false);
}


void editing_manager::add_action(const std::string& name, std::shared_ptr<editing_action_t> action, bool immediate)
{
    if (!action)
    {
        return;
    }

    action->merge_key = session.current_merge_key();

    if(!name.empty())
    {
        action->name = name;
    }

    if(undo_stack_enabled.empty())
    {
        action->undoable = false;
    }
    else
    {
        action->undoable = undo_stack_enabled.top();
    }

    if(!immediate)
    {
        action->detach();
    }
    
    if(immediate)
    {
        // Only this action. Draining the whole queue here would run actions that were deferred
        // on purpose - a delete queued from a panel still holding component references - from
        // inside whatever called do_action, while it holds its own.
        execute_action(action);
        return;
    }
    pending_actions.push_back(std::move(action));
}


void editing_manager::push_undo_stack_enabled(bool enabled)
{
    bool last_enabled = true;
    if(!undo_stack_enabled.empty())
    {
        last_enabled = undo_stack_enabled.top();
    }

    undo_stack_enabled.push(enabled && last_enabled);
}
void editing_manager::pop_undo_stack_enabled()
{
    undo_stack_enabled.pop();
}

namespace
{
/// One undo step of @p steps, which ran already, named after the first.
auto make_executed_undo_step(std::vector<std::shared_ptr<editing_action_t>> steps) -> std::shared_ptr<editing_action_t>
{
    auto combined = std::make_shared<sequence_action_t>();
    const auto& first = steps.front();
    combined->name = first->name;
    combined->undoable = first->undoable;
    combined->merge_key = first->merge_key;
    combined->execution_count = first->execution_count;
    combined->first_run_done = true;
    combined->sub_actions = std::move(steps);
    return combined;
}
} // namespace

editing_manager::undo_group::undo_group(editing_manager* manager) : em_(manager)
{
    if(em_ != nullptr)
    {
        outer_ = std::exchange(em_->open_undo_group, this);
    }
}

editing_manager::undo_group::~undo_group()
{
    if(em_ == nullptr)
    {
        return;
    }
    em_->open_undo_group = outer_;
    if(steps_.empty())
    {
        return;
    }
    // A step alone stays what it is, so a drag still merges into it.
    em_->add_undo_step(steps_.size() == 1 ? std::move(steps_.front()) : make_executed_undo_step(std::move(steps_)));
}

void editing_manager::add_undo_step(std::shared_ptr<editing_action_t> action)
{
    if(open_undo_group != nullptr)
    {
        open_undo_group->steps_.push_back(std::move(action));
        return;
    }
    undo_stack.push_if_undoable(std::move(action));
}

void editing_manager::execute_action(std::shared_ptr<editing_action_t>& action)
{
    if(!action)
    {
        return;
    }
    action->execution_count++;
    action->do_action();
    fold_armature_rebuilds(action);
    on_action_executed(action);
    // Moved to the undo stack if undoable; merging is handled there, now that it has run.
    if(action->is_undoable())
    {
        add_undo_step(std::move(action));
    }
}

void editing_manager::fold_armature_rebuilds(std::shared_ptr<editing_action_t>& action)
{
    auto steps = editor_actions::rebuild_pending_armatures(engine::context());
    if(steps.empty())
    {
        return;
    }
    // One undo step for the change and the node entities it replaced: undo puts the old nodes
    // back before the old mesh rebinds them by name.
    std::vector<std::shared_ptr<editing_action_t>> all{std::move(action)};
    all.insert(all.end(), steps.begin(), steps.end());
    action = make_executed_undo_step(std::move(all));
}

void editing_manager::execute_actions()
{
    while(!pending_actions.empty())
    {
        auto actions = std::move(pending_actions);
        for(auto& action : actions)
        {
            execute_action(action);
        }
    }

}

auto editing_manager::undo() -> std::shared_ptr<editing_action_t>
{
    if(!undo_stack.can_undo())
    {
        return nullptr;
    }
    auto action = undo_stack.undo();
    if(action)
    {
        mark_changed_by(*action);
    }
    return action;
}

auto editing_manager::redo() -> std::shared_ptr<editing_action_t>
{
    if(!undo_stack.can_redo())
    {
        return nullptr;
    }
    auto action = undo_stack.redo();
    if(action)
    {
        mark_changed_by(*action);
    }
    return action;
}

void editing_manager::mark_changed_by(const editing_action_t& action)
{
    if(!action.modifies_scene_content())
    {
        return;
    }
    ++edit_revision_;
    (action.edits_prefab ? prefab_has_unsaved_changes_ : has_unsaved_changes_) = true;
}

void editing_manager::on_action_executed(std::shared_ptr<editing_action_t> action)
{
    action->edits_prefab = is_prefab_mode();
    mark_changed_by(*action);

    // Auto-rebuild reflection probes on any scene-mutating action while editing, so moving environment
    // geometry refreshes the bakes in the background.
    // We intentionally do nothing in play mode - runtime behavior is governed by probe_update_mode.
    if(action->modifies_scene_content())
    {
        if(auto_rebuild_reflection_probes)
        {
            auto& ctx = engine::context();
            auto& play = ctx.get_cached<play_mode>();
            if(!play.is_active())
            {
                // Time-sliced rebuild so repeated gizmo drags don't stall the editor.
                editor_actions::rebuild_reflection_probes(ctx, false);
            }
        }
    }
}

} // namespace unravel
