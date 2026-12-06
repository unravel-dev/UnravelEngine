#include "scene_changes_action.h"

#include <editor/editing/editing_manager.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspectors.h>
#include <engine/ecs/components/prefab_component.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/scripting/ecs/components/script_component.h>

#include <logging/logging.h>

#include <algorithm>
#include <exception>

namespace unravel
{
namespace
{

void forget_recorded_entity(entt::handle entity)
{
    engine::context().get_cached<editing_manager>().forget_entity(entity);
}

auto find_recorded_entity(const std::unordered_map<hpp::uuid, entt::handle>& entities, const hpp::uuid& id)
    -> entt::handle
{
    if(id.is_nil())
    {
        return {};
    }
    const auto it = entities.find(id);
    return it != entities.end() && it->second.valid() ? it->second : entt::handle{};
}

void mark_recorded_components(entt::handle entity,
                              const recorded_entity_state& before,
                              const recorded_entity_state& after,
                              std::vector<scene_changes_action_t::marked_override>& marked)
{
    auto mark = [&](prefab_override_record record)
    {
        marked.push_back({false, std::move(record), {}});
    };
    // An instance's own overrides and removals are not overrides of it: the step's records keep them.
    const auto bookkeeping = entt::type_hash<prefab_component>::value();
    for(const auto& now : after.components)
    {
        if(now.type == bookkeeping)
        {
            continue;
        }
        const auto* was = before.find_component(now.type);
        const bool had = was != nullptr && !was->state.empty();
        // A component the code added marks nothing, as adding one in the Inspector does.
        if(!had)
        {
            continue;
        }
        if(now.state.empty())
        {
            mark(prefab_override_context::mark_component_removed(entity, was->meta));
        }
        else if(now.state != was->state)
        {
            mark(prefab_override_context::mark_changed_properties(entity, now.meta, was->state));
        }
    }
    // A whole state lists only the components the entity has: one missing after the run was removed.
    for(const auto& was : before.components)
    {
        if(was.type != bookkeeping && !was.state.empty() && after.find_component(was.type) == nullptr)
        {
            mark(prefab_override_context::mark_component_removed(entity, was.meta));
        }
    }
}

void mark_recorded_place(entt::handle entity,
                         const recorded_entity_state& before,
                         const recorded_entity_state& after,
                         const std::unordered_map<hpp::uuid, entt::handle>& entities,
                         std::vector<scene_changes_action_t::marked_override>& marked)
{
    if(!before.has_transform || !after.has_transform)
    {
        return;
    }
    if(before.parent != after.parent)
    {
        // As the Set Parent action records a move: the placement within an instance, or the subtree leaving it.
        scene_changes_action_t::marked_override reparent;
        reparent.is_reparent = true;
        reparent.reparent = prefab_override_context::mark_entity_reparented(entity,
                                                                            find_recorded_entity(entities, before.parent),
                                                                            find_recorded_entity(entities, after.parent));
        marked.push_back(std::move(reparent));
    }
    else
    {
        const auto& was = before.local_transform;
        const auto& now = after.local_transform;
        const bool position = was.get_position() != now.get_position();
        const bool rotation = was.get_rotation() != now.get_rotation();
        const bool scale = was.get_scale() != now.get_scale();
        const bool skew = was.get_skew() != now.get_skew();
        if(position || rotation || scale || skew)
        {
            prefab_override_context::mark_transform_as_changed(entity, position, rotation, scale, skew);
        }
    }
    if(before.active != after.active)
    {
        prefab_override_context::mark_active_as_changed(entity);
    }
}

void mark_recorded_scripts(entt::handle entity,
                           const recorded_entity_state& before,
                           const recorded_entity_state& after,
                           std::vector<scene_changes_action_t::marked_override>& marked)
{
    if(!before.has_scripts || !after.has_scripts || !before.has_script_component)
    {
        return;
    }
    for(size_t i = 0; i < before.scripts.size(); ++i)
    {
        const auto& was = before.scripts[i];
        const bool is_kept = std::any_of(after.scripts.begin(),
                                         after.scripts.end(),
                                         [&](const recorded_script& now)
                                         {
                                             return now.slot == was.slot;
                                         });
        if(!is_kept)
        {
            marked.push_back(
                {false, prefab_override_context::mark_script_removed(entity, was.slot, was.type_name, i), {}});
        }
    }
    // Each kept script's fields, compared with the same slot's before the run.
    if(after.has_script_component && after.scripts_state != before.scripts_state)
    {
        marked.push_back({false,
                          prefab_override_context::mark_changed_properties(entity,
                                                                           entt::resolve<script_component>(),
                                                                           before.scripts_state),
                          {}});
    }
}

} // namespace

scene_changes_action_t::scene_changes_action_t(std::string step_name,
                                               scene_change_set recorded,
                                               std::vector<prefab_removal_record> removals)
    : changes(std::move(recorded)),
      removal_records(std::move(removals))
{
    name = std::move(step_name);
}

void scene_changes_action_t::do_action()
{
    if(!is_valid())
    {
        return;
    }
    if(!is_edit_live)
    {
        removal_records.clear();
        changes.restore_after(
            [this](entt::handle top)
            {
                forget_recorded_entity(top);
                removal_records.push_back(prefab_override_context::mark_entity_as_removed(top));
            });
    }
    is_edit_live = false;
    mark_overrides();
}

void scene_changes_action_t::undo_action()
{
    if(!is_valid())
    {
        return;
    }
    changes.restore_before(
        [](entt::handle top)
        {
            forget_recorded_entity(top);
        });
    // The records go back in the reverse of the order they were made, once their entities are back where they were.
    for(auto it = marked_overrides.rbegin(); it != marked_overrides.rend(); ++it)
    {
        if(it->is_reparent)
        {
            prefab_override_context::restore_entity_reparent(it->reparent);
        }
        else
        {
            prefab_override_context::restore_overrides(it->overrides);
        }
    }
    marked_overrides.clear();
    for(auto it = removal_records.rbegin(); it != removal_records.rend(); ++it)
    {
        prefab_override_context::restore_entity_removal(*it);
    }
}

auto scene_changes_action_t::is_valid() const -> bool
{
    return changes.registry != nullptr;
}

void scene_changes_action_t::mark_overrides()
{
    marked_overrides.clear();
    const auto entities = changes.find_entities(true);
    for(const auto& change : changes.changes)
    {
        if(!change.before || !change.after)
        {
            continue;
        }
        auto entity = find_recorded_entity(entities, change.id);
        if(!entity)
        {
            continue;
        }
        mark_recorded_components(entity, *change.before, *change.after, marked_overrides);
        mark_recorded_place(entity, *change.before, *change.after, entities, marked_overrides);
        mark_recorded_scripts(entity, *change.before, *change.after, marked_overrides);
    }
}

auto record_scene_changes(scene& target_scene,
                          const std::string& name,
                          const std::vector<entt::handle>& targets,
                          const std::function<void()>& run,
                          bool check_whole_scene) -> scene_changes_record
{
    scene_changes_record record;
    std::vector<prefab_removal_record> removals;
    scene_change_recorder recorder(*target_scene.registry);
    recorder.check_whole_scene = check_whole_scene;
    recorder.on_destroy = [&removals](entt::handle top)
    {
        forget_recorded_entity(top);
        removals.push_back(prefab_override_context::mark_entity_as_removed(top));
    };
    if(!recorder.start())
    {
        return record;
    }
    record.is_recorded = true;
    for(const auto& target : targets)
    {
        recorder.reach_entity(target);
    }
    try
    {
        run();
    }
    catch(const std::exception& e)
    {
        // What the code changed before it failed is still changed, so it still becomes the undo step.
        APPLOG_ERROR("'{}' failed while the editor recorded its changes: {}", name, e.what());
    }
    auto changes = recorder.stop();
    record.missed = recorder.get_missed_changes();
    record.saved_entity_count = recorder.get_saved_entity_count();
    if(changes.empty())
    {
        // Nothing to undo: the removals marked on instances go too.
        for(auto it = removals.rbegin(); it != removals.rend(); ++it)
        {
            prefab_override_context::restore_entity_removal(*it);
        }
        return record;
    }
    record.action = std::make_shared<scene_changes_action_t>(name, std::move(changes), std::move(removals));
    return record;
}

} // namespace unravel
