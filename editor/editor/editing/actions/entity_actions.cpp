#include "entity_actions.h"

#include <numeric>
#include "reflection/reflection.h"
#include <editor/editing/animation_preview.h>
#include <editor/editing/editing_manager.h>
#include <editor/editing/editor_actions.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspectors.h>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/scene.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/layer_component.h>
#include <engine/navigation/ecs/components/nav_link_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/shape_fit.h>
#include <engine/rendering/ecs/components/line_component.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/components/text_component.h>
#include <engine/rendering/material.h>
#include <engine/scripting/ecs/components/script_component.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/meta/ecs/components/script_component.hpp>
#include <engine/meta/ecs/entity.hpp>
#include <engine/ui/ecs/components/ui_document_component.h>
#include <engine/engine.h>
#include <serialization/associative_archive.h>
#include <serialization/document_paths.h>
#include <serialization/binary_archive.h>

namespace unravel
{

namespace
{
/// Adds a component of @p type as a user gets a new one, started from what the entity is: a body has the shape of its
/// entity's model, unless it needs none of its own (find_body_shape_problem). Undo adds the bare component instead, and loads the state it had.
auto add_new_component(entt::handle entity, const entt::meta_type& type) -> bool
{
    const bool is_added = type.invoke("component_add"_hs, {}, entity).cast<bool>();
    if(is_added && type == entt::resolve<physics_component>() && !find_body_shape_problem(entity).empty())
    {
        if(const auto shape = editor_actions::find_shape_for_model(entity))
        {
            entity.get<physics_component>().set_shapes({*shape});
        }
    }
    return is_added;
}

auto restore_root_from_serialized_subtree(entt::registry& registry, hpp::string_view blob) -> entt::handle
{
    if(blob.empty())
    {
        return {};
    }
    // Scratch entity for deserialization. Gameplay never sees it, so its teardown must
    // not announce anything - but it still goes through the funnel, so a partially
    // loaded subtree under it is disposed of the same way as any other.
    scene::scoped_destroy_suppression no_announce;

    entt::entity stub = registry.create();
    entt::handle handle(registry, stub);
    try
    {
        load_from_view(blob, handle);
    }
    catch(const std::exception&)
    {
        scene::destroy_entity(entt::handle(registry, stub));
        return {};
    }
    if(handle)
    {
        if(handle.entity() != stub)
        {
            scene::destroy_entity(entt::handle(registry, stub));
        }
        return handle;
    }
    scene::destroy_entity(entt::handle(registry, stub));
    return {};
}

void collect_subtree_uuid_preorder(entt::const_handle obj, std::vector<hpp::uuid>& out)
{
    if(!obj)
    {
        return;
    }
    auto& trans_comp = obj.get<transform_component>();
    auto* id_comp = obj.try_get<id_component>();
    if(!id_comp || id_comp->id.is_nil())
    {
        return;
    }
    out.push_back(id_comp->id);
    for(auto child : trans_comp.get_children())
    {
        collect_subtree_uuid_preorder(child, out);
    }
}

void apply_subtree_uuid_preorder(entt::handle obj, const std::vector<hpp::uuid>& uids, size_t& next)
{
    if(!obj || next >= uids.size())
    {
        return;
    }
    auto& trans_comp = obj.get<transform_component>();
    auto& id_comp = obj.get_or_emplace<id_component>();
    id_comp.id = uids[next++];
    for(auto child : trans_comp.get_children())
    {
        apply_subtree_uuid_preorder(child, uids, next);
    }
}

/// Where each root stands among its siblings, for putting it back there.
auto collect_sibling_places(const std::vector<entt::handle>& roots) -> std::vector<size_t>
{
    std::vector<size_t> places;
    places.reserve(roots.size());
    for(const auto& root : roots)
    {
        places.push_back(root ? root.get<transform_component>().get_sibling_index() : 0);
    }
    return places;
}

/// Puts restored roots back at their places among their siblings, the lowest place first so each lands where it was.
void restore_sibling_places(const std::vector<entt::handle>& restored, const std::vector<size_t>& places)
{
    std::vector<size_t> sequence(std::min(restored.size(), places.size()));
    std::iota(sequence.begin(), sequence.end(), size_t{0});
    std::stable_sort(sequence.begin(),
                     sequence.end(),
                     [&](size_t lhs, size_t rhs)
                     {
                         return places[lhs] < places[rhs];
                     });
    for(const auto i : sequence)
    {
        if(restored[i])
        {
            restored[i].get<transform_component>().set_sibling_index(places[i]);
        }
    }
}
} // namespace

create_entities_action_t::create_entities_action_t(std::function<std::vector<entt::handle>()> factory_fn)
    : factory(std::move(factory_fn))
{
    name = "Create Entities";
}

create_entities_action_t::create_entities_action_t(std::function<entt::handle()> factory_fn)
{
    name = "Create Entity";
    auto single = std::move(factory_fn);
    factory = [single = std::move(single)]() -> std::vector<entt::handle>
    {
        auto ent = single ? single() : entt::handle{};
        if(!ent)
        {
            return {};
        }
        return {ent};
    };
}

void create_entities_action_t::do_action()
{
    if(!captured)
    {
        if(!factory)
        {
            return;
        }

        // A clone of a previewed entity would copy the preview's pose.
        animation_entity_preview::stop_all();
        auto produced = factory();
        // Collapse to top-level only in case the factory returns a redundant parent/child pair.
        auto roots = transform_component::get_top_level_entities(produced);

        serialized_roots.reserve(roots.size());
        root_entities.reserve(roots.size());
        parent_entities.reserve(roots.size());
        subtree_uuids.reserve(roots.size());

        for(auto root : roots)
        {
            if(!root)
            {
                continue;
            }
            auto* id_comp = root.try_get<id_component>();
            if(!id_comp || id_comp->id.is_nil())
            {
                continue;
            }

            entt::uhandle parent_uh{};
            if(auto* tr = root.try_get<transform_component>())
            {
                auto parent = tr->get_parent();
                if(parent && parent.try_get<id_component>())
                {
                    parent_uh = entt::make_uhandle(parent);
                }
            }

            subtree_uuids.emplace_back();
            collect_subtree_uuid_preorder(static_cast<entt::const_handle>(root), subtree_uuids.back());
            if(subtree_uuids.back().empty())
            {
                subtree_uuids.pop_back();
                continue;
            }

            std::stringstream ss;
            {
                // Undo snapshot: replayed by this process and never shown to anyone.
                serialization::scoped_output_format binary(serialization::output_format::binary);
                save_to_stream(ss, static_cast<entt::const_handle>(root));
            }
            serialized_roots.emplace_back(ss.str());
            root_entities.emplace_back(entt::make_uhandle(root));
            parent_entities.emplace_back(parent_uh);
            sibling_places.push_back(root.get<transform_component>().get_sibling_index());
        }

        captured = true;
        // Release any state held by the factory - subsequent redos restore from the snapshot.
        factory = {};
        return;
    }

    // Redo path: recreate each root from its serialized snapshot (mirrors delete_entities_action_t::undo_action).
    if(root_entities.empty() || !root_entities.front().registry || serialized_roots.empty())
    {
        return;
    }
    entt::registry& registry = *root_entities.front().registry;
    std::vector<entt::handle> restored_roots(serialized_roots.size());
    for(size_t i = 0; i < serialized_roots.size(); ++i)
    {
        auto restored = restore_root_from_serialized_subtree(registry, serialized_roots[i]);
        restored_roots[i] = restored;
        if(!restored || i >= parent_entities.size())
        {
            continue;
        }
        if(i < subtree_uuids.size() && !subtree_uuids[i].empty())
        {
            size_t next_uid = 0;
            apply_subtree_uuid_preorder(restored, subtree_uuids[i], next_uid);
        }
        const auto& parent_uh = parent_entities[i];
        if(!parent_uh.registry || parent_uh.uuid.is_nil())
        {
            continue;
        }
        auto* tr = restored.try_get<transform_component>();
        if(!tr)
        {
            continue;
        }
        auto desired_parent = parent_uh.resolve();
        if(!desired_parent)
        {
            continue;
        }
        auto current_parent = tr->get_parent();
        if(!current_parent || current_parent != desired_parent)
        {
            tr->set_parent(desired_parent, false);
        }

        // After reparenting, because the record names the instance that contained it and that
        // is only knowable once the entity is back where it was.
        if(i < removal_records.size())
        {
            prefab_override_context::restore_entity_removal(removal_records[i]);
        }
    }
    restore_sibling_places(restored_roots, sibling_places);
}

void create_entities_action_t::undo_action()
{
    if(!captured)
    {
        return;
    }

    auto& ctx = engine::context();
    auto& em = ctx.get_cached<editing_manager>();

    removal_records.assign(root_entities.size(), {});
    animation_entity_preview::stop_all();

    const auto targets = entt::resolve_uhandles(root_entities);
    em.forget_entities(targets);
    // Every place before any root goes: the ones after a destroyed root move up.
    for(size_t i = 0; i < sibling_places.size(); ++i)
    {
        if(targets[i])
        {
            sibling_places[i] = targets[i].get<transform_component>().get_sibling_index();
        }
    }

    // Re-snapshot each root before destroying it so that any out-of-band edits made since creation
    // (or since the last redo) are preserved on the next redo - parent may also have changed.
    for(size_t i = 0; i < targets.size(); ++i)
    {
        const auto& target = targets[i];
        if(!target)
        {
            continue;
        }

        entt::uhandle parent_uh{};
        if(auto* tr = target.try_get<transform_component>())
        {
            auto parent = tr->get_parent();
            if(parent && parent.try_get<id_component>())
            {
                parent_uh = entt::make_uhandle(parent);
            }
        }
        if(i < parent_entities.size())
        {
            parent_entities[i] = parent_uh;
        }
        if(i < subtree_uuids.size())
        {
            subtree_uuids[i].clear();
            collect_subtree_uuid_preorder(static_cast<entt::const_handle>(target), subtree_uuids[i]);
        }
        if(i < serialized_roots.size())
        {
            std::stringstream ss;
            {
                serialization::scoped_output_format binary(serialization::output_format::binary);
                save_to_stream(ss, static_cast<entt::const_handle>(target));
            }
            serialized_roots[i] = ss.str();
        }

        // Destroying an entity inside a prefab instance records it on that instance. The
        // record has to be kept, because the entity coming back on redo does not bring it
        // back - it lives on the container, not on the entity.
        if(i < removal_records.size())
        {
            removal_records[i] = prefab_override_context::mark_entity_as_removed(target);
        }
        scene::destroy_entity(target);
    }
}

auto create_entities_action_t::is_mergeable(const editing_action_t& /*previous*/) const -> bool
{
    return false;
}

auto create_entities_action_t::is_valid() const -> bool
{
    if(!captured)
    {
        // Pre-execution: valid as long as we have a factory to run.
        return static_cast<bool>(factory);
    }
    if(serialized_roots.empty() || serialized_roots.size() != root_entities.size()
       || parent_entities.size() != root_entities.size())
    {
        return false;
    }
    if(subtree_uuids.size() != serialized_roots.size())
    {
        return false;
    }
    for(const auto& root_uh : root_entities)
    {
        if(!root_uh.registry || root_uh.uuid.is_nil())
        {
            return false;
        }
    }
    for(const auto& uids : subtree_uuids)
    {
        if(uids.empty())
        {
            return false;
        }
    }
    return true;
}

delete_entities_action_t::delete_entities_action_t(std::vector<entt::handle> entities)
{
    name = "Delete Entities";
    if(entities.empty())
    {
        return;
    }

    // The snapshot an undo restores holds the entities' own pose, not a preview's.
    animation_entity_preview::stop_all();
    auto roots = transform_component::get_top_level_entities(entities);
    serialized_roots.reserve(roots.size());
    root_entities.reserve(roots.size());
    parent_entities.reserve(roots.size());
    subtree_uuids.reserve(roots.size());
    for(auto root : roots)
    {
        if(!root)
        {
            continue;
        }
        auto* id_comp = root.try_get<id_component>();
        if(!id_comp || id_comp->id.is_nil())
        {
            continue;
        }
        entt::uhandle parent_uh{};
        if(auto* tr = root.try_get<transform_component>())
        {
            auto parent = tr->get_parent();
            if(parent && parent.try_get<id_component>())
            {
                parent_uh = entt::make_uhandle(parent);
            }
        }
        subtree_uuids.emplace_back();
        collect_subtree_uuid_preorder(static_cast<entt::const_handle>(root), subtree_uuids.back());
        if(subtree_uuids.back().empty())
        {
            subtree_uuids.pop_back();
            continue;
        }
        std::stringstream ss;
        {
            serialization::scoped_output_format binary(serialization::output_format::binary);
            save_to_stream(ss, static_cast<entt::const_handle>(root));
        }
        serialized_roots.emplace_back(ss.str());
        root_entities.emplace_back(entt::make_uhandle(root));
        parent_entities.emplace_back(parent_uh);
        sibling_places.push_back(root.get<transform_component>().get_sibling_index());
    }
}

void delete_entities_action_t::do_action()
{
    if(!is_valid())
    {
        return;
    }
    auto& ctx = engine::context();
    auto& em = ctx.get_cached<editing_manager>();

    removal_records.assign(root_entities.size(), {});

    const auto targets = entt::resolve_uhandles(root_entities);
    em.forget_entities(targets);
    for(size_t i = 0; i < targets.size(); ++i)
    {
        const auto& target = targets[i];
        if(!target)
        {
            continue;
        }

        // Kept so undo can put it back. Deleting an entity inside a prefab instance records
        // it on that instance - as a removed entity, or as a removed nested instance - and
        // restoring the entity restores none of that, so the instance would go on listing
        // something that is there again and the next resync would delete it a second time.
        removal_records[i] = prefab_override_context::mark_entity_as_removed(target);
        scene::destroy_entity(target);
    }
}

void delete_entities_action_t::undo_action()
{
    if(root_entities.empty() || !root_entities.front().registry || serialized_roots.empty())
    {
        return;
    }
    entt::registry& registry = *root_entities.front().registry;
    std::vector<entt::handle> restored_roots(serialized_roots.size());
    for(size_t i = 0; i < serialized_roots.size(); ++i)
    {
        auto restored = restore_root_from_serialized_subtree(registry, serialized_roots[i]);
        restored_roots[i] = restored;
        if(!restored || i >= parent_entities.size())
        {
            continue;
        }
        if(i < subtree_uuids.size() && !subtree_uuids[i].empty())
        {
            size_t next_uid = 0;
            apply_subtree_uuid_preorder(restored, subtree_uuids[i], next_uid);
        }
        const auto& parent_uh = parent_entities[i];
        if(!parent_uh.registry || parent_uh.uuid.is_nil())
        {
            continue;
        }
        auto* tr = restored.try_get<transform_component>();
        if(!tr)
        {
            continue;
        }
        auto desired_parent = parent_uh.resolve();
        if(!desired_parent)
        {
            continue;
        }
        auto current_parent = tr->get_parent();
        if(!current_parent || current_parent != desired_parent)
        {
            tr->set_parent(desired_parent, false);
        }

        // After reparenting: the record names the instance that contained the entity, which is
        // only reachable once it is back where it was. Without this the entity returns while
        // its instance still lists it as removed, and the next resync deletes it again.
        if(i < removal_records.size())
        {
            prefab_override_context::restore_entity_removal(removal_records[i]);
        }
    }
    restore_sibling_places(restored_roots, sibling_places);
}

auto delete_entities_action_t::is_valid() const -> bool
{
    if(serialized_roots.empty() || serialized_roots.size() != root_entities.size()
       || parent_entities.size() != root_entities.size())
    {
        return false;
    }
    if(subtree_uuids.size() != serialized_roots.size())
    {
        return false;
    }
    for(const auto& root_uh : root_entities)
    {
        if(!root_uh.registry || root_uh.uuid.is_nil())
        {
            return false;
        }
    }
    for(const auto& uids : subtree_uuids)
    {
        if(uids.empty())
        {
            return false;
        }
    }
    return true;
}

auto delete_entities_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    return false;
}

entity_add_component_action_t::entity_add_component_action_t(entt::handle ent, const entt::meta_type& ctype)
    : entity(entt::make_uhandle(ent)), component_type(ctype)
{
    name = "Add Component " + entt::get_pretty_name(component_type);
}

void entity_add_component_action_t::do_action()
{
    if(auto ent = entity.resolve())
    {
        do_was_successful = add_new_component(ent, component_type);
    }
}

void entity_add_component_action_t::undo_action()
{
    // A component the entity already had was not added here, so undo must not take it away.
    if(auto ent = entity.resolve(); ent && do_was_successful)
    {
        component_type.invoke("component_remove"_hs, {}, ent);
    }
}

auto entity_add_component_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    return false;
}

auto entity_add_component_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && component_type;
}

void entity_add_component_action_t::draw_in_inspector(rtti::context& ctx)
{
    //draw_in_inspector_impl(ctx, component_type, component_type, {});
}

entity_remove_component_action_t::entity_remove_component_action_t(entt::handle ent, const entt::meta_type& ctype)
    : entity(entt::make_uhandle(ent)), component_type(ctype)
{
    name = "Remove Component " + entt::get_pretty_name(component_type);
}

void entity_remove_component_action_t::do_action()
{
    if(auto ent = entity.resolve())
    {
        stream = {};
        component_type.invoke("component_save"_hs, {}, ent, entt::forward_as_meta(stream));
        do_was_successful = component_type.invoke("component_remove"_hs, {}, ent).cast<bool>();
        if(do_was_successful)
        {
            prefab_record = prefab_override_context::mark_component_removed(ent, component_type);
        }
    }
}

void entity_remove_component_action_t::undo_action()
{
    if(auto ent = entity.resolve(); ent && do_was_successful)
    {
        component_type.invoke("component_add"_hs, {}, ent);
        stream.seekg(0);
        component_type.invoke("component_load"_hs, {}, ent, entt::forward_as_meta(stream));
        prefab_override_context::restore_overrides(prefab_record);
        prefab_record = {};
    }
}

auto entity_remove_component_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    return false;
}

auto entity_remove_component_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && component_type;
}

void entity_remove_component_action_t::draw_in_inspector(rtti::context& ctx)
{
    //draw_in_inspector_impl(ctx, component_type, component_type, {});
}

// Transform Move Action Implementation
entity_set_active_action_t::entity_set_active_action_t(entt::handle ent, bool old_active, bool new_active)
    : entity(entt::make_uhandle(ent)), old_active(old_active), new_active(new_active)
{
    name = "Set Active";
}

void entity_set_active_action_t::do_action()
{
    if(auto ent = entity.resolve())
    {
        if(auto transform = ent.try_get<transform_component>())
        {
            transform->set_active(new_active);
            prefab_override_context::mark_active_as_changed(ent);
        }
    }
}

void entity_set_active_action_t::undo_action()
{
    if(auto ent = entity.resolve())
    {
        if(auto transform = ent.try_get<transform_component>())
        {
            transform->set_active(old_active);
            prefab_override_context::mark_active_as_changed(ent);
        }
    }
}

auto entity_set_active_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    const auto& prev = static_cast<const entity_set_active_action_t&>(previous);
    return entity == prev.entity;
}

void entity_set_active_action_t::merge_with(const editing_action_t& previous)
{
    const auto& prev = static_cast<const entity_set_active_action_t&>(previous);
    old_active = prev.old_active;
}

auto entity_set_active_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && ent.try_get<transform_component>();
}

void entity_set_active_action_t::draw_in_inspector(rtti::context& ctx)
{
    draw_in_inspector_impl(ctx, old_active, new_active, {});
}

entity_set_name_action_t::entity_set_name_action_t(entt::handle ent, const std::string& old_name, const std::string& new_name)
    : entity(entt::make_uhandle(ent)), old_name(old_name), new_name(new_name)
{
    name = "Set Name";
}

void entity_set_name_action_t::do_action()
{
    if(auto ent = entity.resolve())
    {
        if(auto tag = ent.try_get<tag_component>())
        {
            tag->name = new_name;
            prefab_override_context::mark_property_as_changed(ent, entt::resolve<tag_component>(), "name");
        }
    }
}

void entity_set_name_action_t::undo_action()
{
    if(auto ent = entity.resolve())
    {
        if(auto tag = ent.try_get<tag_component>())
        {
            tag->name = old_name;
            prefab_override_context::mark_property_as_changed(ent, entt::resolve<tag_component>(), "name");
        }
    }
}

void entity_set_name_action_t::draw_in_inspector(rtti::context& ctx)
{
    draw_in_inspector_impl(ctx, old_name, new_name, {});
}

auto entity_set_name_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    const auto& prev = static_cast<const entity_set_name_action_t&>(previous);
    return entity == prev.entity;
}

void entity_set_name_action_t::merge_with(const editing_action_t& previous)
{
    const auto& prev = static_cast<const entity_set_name_action_t&>(previous);
    old_name = prev.old_name;
}

auto entity_set_name_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && ent.try_get<tag_component>();
}

entity_set_tag_action_t::entity_set_tag_action_t(entt::handle ent, const std::string& old_tag, const std::string& new_tag)  
    : entity(entt::make_uhandle(ent)), old_tag(old_tag), new_tag(new_tag)
{
    name = "Set Tag";
}
    
void entity_set_tag_action_t::do_action()
{
    if(auto ent = entity.resolve())
    {
        if(auto tag = ent.try_get<tag_component>())
        {
            tag->tag = new_tag;
            prefab_override_context::mark_property_as_changed(ent, entt::resolve<tag_component>(), "tag");
        }
    }
}

void entity_set_tag_action_t::undo_action()
{
    if(auto ent = entity.resolve())
    {
        if(auto tag = ent.try_get<tag_component>())
        {
            tag->tag = old_tag;
            prefab_override_context::mark_property_as_changed(ent, entt::resolve<tag_component>(), "tag");
        }
    }
}

auto entity_set_tag_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    const auto& prev = static_cast<const entity_set_tag_action_t&>(previous);
    return entity == prev.entity;
}

void entity_set_tag_action_t::merge_with(const editing_action_t& previous)
{
    const auto& prev = static_cast<const entity_set_tag_action_t&>(previous);
    old_tag = prev.old_tag;
}

auto entity_set_tag_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && ent.try_get<tag_component>();
}

void entity_set_tag_action_t::draw_in_inspector(rtti::context& ctx)
{
    draw_in_inspector_impl(ctx, old_tag, new_tag, {});
}

entity_set_layers_action_t::entity_set_layers_action_t(entt::handle ent, int old_mask, int new_mask)
    : entity(entt::make_uhandle(ent)), old_mask(old_mask), new_mask(new_mask)
{
    name = "Set Layers";
}

void entity_set_layers_action_t::do_action()
{
    if(auto ent = entity.resolve())
    {
        if(auto layer = ent.try_get<layer_component>())
        {
            layer->layers.mask = new_mask;
            prefab_override_context::mark_property_as_changed(ent, entt::resolve<layer_component>(), "layers");
        }
    }
}

void entity_set_layers_action_t::undo_action()
{
    if(auto ent = entity.resolve())
    {
        if(auto layer = ent.try_get<layer_component>())
        {
            layer->layers.mask = old_mask;
            prefab_override_context::mark_property_as_changed(ent, entt::resolve<layer_component>(), "layers");
        }
    }
}

auto entity_set_layers_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    const auto& prev = static_cast<const entity_set_layers_action_t&>(previous);
    return entity == prev.entity;
}

void entity_set_layers_action_t::merge_with(const editing_action_t& previous)
{
    const auto& prev = static_cast<const entity_set_layers_action_t&>(previous);
    old_mask = prev.old_mask;
}

auto entity_set_layers_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && ent.try_get<layer_component>();
}

void entity_set_layers_action_t::draw_in_inspector(rtti::context& ctx)
{
    draw_in_inspector_impl(ctx, layer_mask{old_mask}, layer_mask{new_mask}, {});
}

entity_set_static_action_t::entity_set_static_action_t(entt::handle ent, bool old_static, bool new_static)
    : entity(entt::make_uhandle(ent)), old_static(old_static), new_static(new_static)
{
    name = "Set Static";
}

void entity_set_static_action_t::do_action()
{
    if(auto ent = entity.resolve())
    {
        if(auto model = ent.try_get<model_component>())
        {
            model->set_static(new_static);
            prefab_override_context::mark_property_as_changed(ent, entt::resolve<model_component>(), "static");
        }
    }
}

void entity_set_static_action_t::undo_action()
{
    if(auto ent = entity.resolve())
    {
        if(auto model = ent.try_get<model_component>())
        {
            model->set_static(old_static);
            prefab_override_context::mark_property_as_changed(ent, entt::resolve<model_component>(), "static");
        }
    }
}

auto entity_set_static_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    const auto& prev = static_cast<const entity_set_static_action_t&>(previous);
    return entity == prev.entity;
}

void entity_set_static_action_t::merge_with(const editing_action_t& previous)
{
    const auto& prev = static_cast<const entity_set_static_action_t&>(previous);
    old_static = prev.old_static;
}

auto entity_set_static_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && ent.try_get<model_component>();
}

void entity_set_static_action_t::draw_in_inspector(rtti::context& ctx)
{
    draw_in_inspector_impl(ctx, old_static, new_static, {});
}

entity_set_materials_action_t::entity_set_materials_action_t(entt::handle ent, const std::vector<asset_handle<material>>& old_materials, const asset_handle<material>& new_material)
    : entity(entt::make_uhandle(ent)), old_materials(old_materials)
{
    new_materials.resize(old_materials.size(), new_material);
    name = "Set Materials";
}

void entity_set_materials_action_t::do_action()
{
    if(auto ent = entity.resolve(); ent && ent.all_of<model_component>())
    {
        auto& model_comp = ent.get<model_component>();
        auto model_copy = model_comp.get_model();
        const auto before = model_copy.get_shared_materials();
        for(size_t i = 0; i < new_materials.size() && i < model_copy.get_shared_materials().size(); ++i)
        {
            model_copy.set_shared_material(new_materials[i], i);
        }
        model_comp.set_model(model_copy);
        prefab_override_context::mark_materials_as_changed(ent, before);
    }
}

void entity_set_materials_action_t::undo_action()
{
    if(auto ent = entity.resolve(); ent && ent.all_of<model_component>() && !old_materials.empty())
    {
        auto& model_comp = ent.get<model_component>();
        auto model_copy = model_comp.get_model();
        const auto before = model_copy.get_shared_materials();
        for(size_t i = 0; i < old_materials.size() && i < model_copy.get_shared_materials().size(); ++i)
        {
            model_copy.set_shared_material(old_materials[i], i);
        }
        model_comp.set_model(model_copy);
        prefab_override_context::mark_materials_as_changed(ent, before);
    }
}

auto entity_set_materials_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    const auto& prev = static_cast<const entity_set_materials_action_t&>(previous);
    return entity == prev.entity;
}

void entity_set_materials_action_t::merge_with(const editing_action_t& previous)
{
    const auto& prev = static_cast<const entity_set_materials_action_t&>(previous);
    old_materials = prev.old_materials;
}

auto entity_set_materials_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && ent.all_of<model_component>() && new_materials.size() == old_materials.size()
           && new_materials.size() > 0 && new_materials[0].is_valid();
}

void entity_set_materials_action_t::draw_in_inspector(rtti::context& ctx)
{

    entt::meta_any old_materials_any = old_materials;
    entt::meta_any new_material_any = new_materials;
    draw_in_inspector_impl(ctx, old_materials_any, new_material_any, {});

    // For now, we'll keep this simple since materials are complex objects
    // Could be enhanced to show material names/paths in the future
}

entity_set_text_bounds_action_t::entity_set_text_bounds_action_t(entt::handle ent, const fsize_t& old_area, const fsize_t& new_area)
    : entity(entt::make_uhandle(ent)), old_area(old_area), new_area(new_area)
{
    name = "Set Text Bounds";
}

void entity_set_text_bounds_action_t::do_action()
{
    if(auto ent = entity.resolve(); ent && ent.all_of<text_component>())
    {
        auto text_comp = ent.try_get<text_component>();
        if(text_comp)
        {
            text_comp->set_area(new_area);
            prefab_override_context::mark_text_area_as_changed(ent);
        }
    }
}

void entity_set_text_bounds_action_t::undo_action()
{
    if(auto ent = entity.resolve(); ent && ent.all_of<text_component>())
    {
        auto text_comp = ent.try_get<text_component>();
        if(text_comp)
        {
            text_comp->set_area(old_area);
            prefab_override_context::mark_text_area_as_changed(ent);
        }
    }
}

auto entity_set_text_bounds_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    const auto& prev = static_cast<const entity_set_text_bounds_action_t&>(previous);
    return entity == prev.entity;
}

void entity_set_text_bounds_action_t::merge_with(const editing_action_t& previous)
{
    const auto& prev = static_cast<const entity_set_text_bounds_action_t&>(previous);
    old_area = prev.old_area;
}

auto entity_set_text_bounds_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && ent.all_of<text_component>();
}

void entity_set_text_bounds_action_t::draw_in_inspector(rtti::context& ctx)
{
    entt::meta_any old_area_any = old_area;
    entt::meta_any new_area_any = new_area;
    draw_in_inspector_impl(ctx, old_area_any, new_area_any, {});
}


entity_set_line_points_action_t::entity_set_line_points_action_t(entt::handle ent,
                                                                 line_points_edit edit,
                                                                 size_t index,
                                                                 std::vector<math::vec3> old_points,
                                                                 std::vector<math::vec3> new_points)
    : entity(entt::make_uhandle(ent))
    , edit(edit)
    , index(index)
    , old_points(std::move(old_points))
    , new_points(std::move(new_points))
{
    name = edit == line_points_edit::move_point ? "Move Line Point" : "Remove Line Point";
}

void entity_set_line_points_action_t::do_action()
{
    auto ent = entity.resolve();
    auto* line = ent ? ent.try_get<line_component>() : nullptr;
    if(line == nullptr)
    {
        return;
    }
    line->points = new_points;
    // The override the Inspector records for the same edit: the point's row, or the list a point left.
    const std::string path = edit == line_points_edit::move_point ? fmt::format("points[{}]", index) : std::string("points");
    prefab_record = prefab_override_context::mark_path_changed(ent, entt::resolve<line_component>(), path, {});
}

void entity_set_line_points_action_t::undo_action()
{
    auto ent = entity.resolve();
    auto* line = ent ? ent.try_get<line_component>() : nullptr;
    if(line == nullptr)
    {
        return;
    }
    line->points = old_points;
    prefab_override_context::restore_overrides(prefab_record);
    prefab_record = {};
}

auto entity_set_line_points_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    // The frames of one drag move the same point of the same line.
    const auto& prior = static_cast<const entity_set_line_points_action_t&>(previous);
    const bool both_move = edit == line_points_edit::move_point && prior.edit == line_points_edit::move_point;
    return both_move && entity == prior.entity && index == prior.index;
}

void entity_set_line_points_action_t::merge_with(const editing_action_t& previous)
{
    // The merged step undoes to where the first one began, its override included: later frames found it recorded.
    const auto& prior = static_cast<const entity_set_line_points_action_t&>(previous);
    old_points = prior.old_points;
    prefab_record = prior.prefab_record;
}

auto entity_set_line_points_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && ent.all_of<line_component>();
}

entity_set_nav_link_end_action_t::entity_set_nav_link_end_action_t(entt::handle ent,
                                                                   bool is_end,
                                                                   const math::vec3& old_point,
                                                                   const math::vec3& new_point)
    : entity(entt::make_uhandle(ent))
    , is_end(is_end)
    , old_point(old_point)
    , new_point(new_point)
{
    name = is_end ? "Move Nav Link End" : "Move Nav Link Start";
}

void entity_set_nav_link_end_action_t::do_action()
{
    auto ent = entity.resolve();
    auto* link = ent ? ent.try_get<nav_link_component>() : nullptr;
    if(link == nullptr)
    {
        return;
    }
    (is_end ? link->end : link->start) = new_point;
    prefab_record =
        prefab_override_context::mark_path_changed(ent, entt::resolve<nav_link_component>(), is_end ? "end" : "start", {});
}

void entity_set_nav_link_end_action_t::undo_action()
{
    auto ent = entity.resolve();
    auto* link = ent ? ent.try_get<nav_link_component>() : nullptr;
    if(link == nullptr)
    {
        return;
    }
    (is_end ? link->end : link->start) = old_point;
    prefab_override_context::restore_overrides(prefab_record);
    prefab_record = {};
}

auto entity_set_nav_link_end_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    // The frames of one drag move the same end of the same link.
    const auto& prior = static_cast<const entity_set_nav_link_end_action_t&>(previous);
    return entity == prior.entity && is_end == prior.is_end;
}

void entity_set_nav_link_end_action_t::merge_with(const editing_action_t& previous)
{
    const auto& prior = static_cast<const entity_set_nav_link_end_action_t&>(previous);
    old_point = prior.old_point;
    prefab_record = prior.prefab_record;
}

auto entity_set_nav_link_end_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && ent.all_of<nav_link_component>();
}

entity_set_ui_document_component_bounds_action_t::entity_set_ui_document_component_bounds_action_t(entt::handle ent, const usize32_t& old_size, const usize32_t& new_size)
    : entity(entt::make_uhandle(ent)), old_size(old_size), new_size(new_size)
{
    name = "Set UI Document Component Bounds";
}

void entity_set_ui_document_component_bounds_action_t::do_action()
{
    if(auto ent = entity.resolve(); ent && ent.all_of<ui_document_component>())
    {
        auto ui_document_comp = ent.try_get<ui_document_component>();
        if(ui_document_comp)
        {
            ui_document_comp->size = new_size;
            prefab_override_context::mark_ui_document_size_as_changed(ent);
        }
    }
}

void entity_set_ui_document_component_bounds_action_t::undo_action()
{
    if(auto ent = entity.resolve(); ent && ent.all_of<ui_document_component>())
    {
        auto ui_document_comp = ent.try_get<ui_document_component>();
        if(ui_document_comp)
        {
            ui_document_comp->size = old_size;
            prefab_override_context::mark_ui_document_size_as_changed(ent);
        }
    }
}

auto entity_set_ui_document_component_bounds_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    const auto& prev = static_cast<const entity_set_ui_document_component_bounds_action_t&>(previous);
    return entity == prev.entity;
}

void entity_set_ui_document_component_bounds_action_t::merge_with(const editing_action_t& previous)
{
    const auto& prev = static_cast<const entity_set_ui_document_component_bounds_action_t&>(previous);
    old_size = prev.old_size;
}

auto entity_set_ui_document_component_bounds_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && ent.all_of<ui_document_component>();
}

void entity_set_ui_document_component_bounds_action_t::draw_in_inspector(rtti::context& ctx)
{
    entt::meta_any old_size_any = old_size;
    entt::meta_any new_size_any = new_size;
    draw_in_inspector_impl(ctx, old_size_any, new_size_any, {});
}

// Script component action implementations
entity_add_script_component_action_t::entity_add_script_component_action_t(entt::handle ent, const std::string& type_name)
    : entity(entt::make_uhandle(ent)), script_type_name(type_name)
{
    name = "Add Script Component " + script_type_name;
}

void entity_add_script_component_action_t::do_action()
{
    if(auto ent = entity.resolve(); ent && !script_type_name.empty())
    {
        auto& ctx = engine::context();
        auto& script_sys = ctx.get_cached<script_system>();
        auto script_type = script_sys.get_type_by_fullname(script_type_name);

        if(script_type.valid())
        {
            auto script_comp = ent.try_get<script_component>();
            if(!script_comp)
            {
                script_comp = &ent.emplace<script_component>();
            }
            script_component::script_object script_obj(script_type.new_instance());
            script_obj.slot = added_slot;
            auto added = script_comp->add_script_component(script_obj);
            added_slot = added.slot;
            do_was_successful = added.pinned != nullptr;
            script_sys.validate_script(ent, added);
        }
    }
}

void entity_add_script_component_action_t::undo_action()
{
    if(auto ent = entity.resolve(); ent && !script_type_name.empty() && do_was_successful)
    {
        auto& ctx = engine::context();
        auto& script_sys = ctx.get_cached<script_system>();
        auto script_type = script_sys.get_type_by_fullname(script_type_name);

        if(script_type.valid())
        {
            auto script_comp = ent.try_get<script_component>();
            if(script_comp)
            {
                if(auto added = script_comp->get_script_component_by_slot(added_slot); added.pinned)
                {
                    script_comp->remove_script_component(added.pinned->get_object());
                    script_comp->process_pending_deletions();
                }
            }
        }
    }
}

auto entity_add_script_component_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    return false;
}

auto entity_add_script_component_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && !script_type_name.empty();
}

void entity_add_script_component_action_t::draw_in_inspector(rtti::context& ctx)
{
    // Could implement visual representation if needed
}

entity_remove_script_component_action_t::entity_remove_script_component_action_t(entt::handle ent, const std::string& type_name, int index)
    : entity(entt::make_uhandle(ent)), script_type_name(type_name), script_index(index)
{
    name = "Remove Script Component " + script_type_name;
    if (index >= 0)
    {
        name += " [" + std::to_string(index) + "]";
    }
}

void entity_remove_script_component_action_t::do_action()
{
    if(auto ent = entity.resolve(); ent && !script_type_name.empty())
    {
        auto& ctx = engine::context();
        auto& script_sys = ctx.get_cached<script_system>();
        auto script_type = script_sys.get_type_by_fullname(script_type_name);

        if(script_type.valid())
        {
            auto script_comp = ent.try_get<script_component>();
            if (script_comp)
            {
                const auto& comps = script_comp->get_script_components();
                const auto is_target_type = [&](const script_component::script_object& script)
                {
                    return script.pinned && script.pinned->get_object().get_type().get_fullname() == script_type_name;
                };

                // The script at the given index, or else the first script of the type.
                auto target = std::end(comps);
                if(script_index >= 0 && script_index < static_cast<int>(comps.size()))
                {
                    const auto at_index = std::next(std::begin(comps), script_index);
                    target = is_target_type(*at_index) ? at_index : std::end(comps);
                }
                else
                {
                    target = std::find_if(std::begin(comps), std::end(comps), is_target_type);
                }

                if(target != std::end(comps))
                {
                    const auto script_obj = *target;
                    removed_index = static_cast<size_t>(std::distance(std::begin(comps), target));

                    // Serialize the script object before removing it
                    removed_script_object_data = {};
                    save_to_stream(removed_script_object_data, ent, script_obj);

                    do_was_successful = script_comp->remove_script_component(script_obj.pinned->get_object());
                    if (do_was_successful)
                    {
                        script_comp->process_pending_deletions();
                        prefab_record = prefab_override_context::mark_script_removed(ent,
                                                                                     script_obj.slot,
                                                                                     script_type_name,
                                                                                     removed_index);
                    }
                }
            }
        }
    }
}

void entity_remove_script_component_action_t::undo_action()
{
    if(auto ent = entity.resolve(); ent && !script_type_name.empty() && do_was_successful)
    {
        auto& ctx = engine::context();
        auto& script_sys = ctx.get_cached<script_system>();
        auto script_type = script_sys.get_type_by_fullname(script_type_name);

        if(script_type.valid())
        {
            auto& script_comp = ent.get_or_emplace<script_component>();
            if(!removed_script_object_data.str().empty())
            {
                try
                {
                    script_component::script_object restored_obj;
                    removed_script_object_data.seekg(0);
                    load_from_stream(removed_script_object_data, ent, restored_obj);

                    // Back where it was, with its slot
                    script_comp.insert_script_component(restored_obj, removed_index);

                }
                catch(...)
                {
                    // Fallback: create new instance if deserialization fails
                    script_comp.add_script_component(script_type);
                }
            }
            else
            {
                // Fallback: create new instance of the type
                script_comp.add_script_component(script_type);
            }
            prefab_override_context::restore_overrides(prefab_record);
            prefab_record = {};
        }
    }
}

auto entity_remove_script_component_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    return false;
}

auto entity_remove_script_component_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && !script_type_name.empty();
}

void entity_remove_script_component_action_t::draw_in_inspector(rtti::context& ctx)
{
    // Could implement visual representation if needed
}

entity_reset_component_action_t::entity_reset_component_action_t(entt::handle ent, const entt::meta_type& ctype)
    : entity(entt::make_uhandle(ent)), component_type(ctype)
{
    name = "Reset Component " + entt::get_pretty_name(component_type);
}

void entity_reset_component_action_t::do_action()
{
    if(auto ent = entity.resolve())
    {
        state_before = prefab_override_context::save_component_state(ent, component_type);
        if(state_before.empty())
        {
            return;
        }
        component_type.invoke("component_remove"_hs, {}, ent);
        add_new_component(ent, component_type);
        prefab_record = prefab_override_context::mark_changed_properties(ent, component_type, state_before);
    }
}

void entity_reset_component_action_t::undo_action()
{
    if(auto ent = entity.resolve(); ent && !state_before.empty())
    {
        component_type.invoke("component_remove"_hs, {}, ent);
        component_type.invoke("component_add"_hs, {}, ent);
        std::stringstream stream(state_before);
        component_type.invoke("component_load"_hs, {}, ent, entt::forward_as_meta(stream));
        prefab_override_context::restore_overrides(prefab_record);
        prefab_record = {};
    }
}

auto entity_reset_component_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    return false;
}

auto entity_reset_component_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && component_type;
}

void entity_reset_component_action_t::draw_in_inspector(rtti::context& ctx)
{
}

auto has_component(entt::handle entity, const entt::meta_type& component_type) -> bool
{
    auto exists = component_type.func("component_exists"_hs);
    return entity && exists && exists.invoke({}, entity).cast<bool>();
}

auto get_component_state_paths(const entt::meta_type& component_type) -> serialization::path_set
{
    if(component_type == entt::resolve<transform_component>())
    {
        return {"local_transform", "active"};
    }
    return {};
}

void load_component_state(entt::handle entity, const entt::meta_type& component_type, const std::string& state)
{
    std::stringstream stream(state);
    const auto paths = get_component_state_paths(component_type);
    // A path filter already in force (a load of what one edit changed) decides on its own.
    if(paths.empty() || serialization::get_path_context() != nullptr)
    {
        component_type.invoke("component_load"_hs, {}, entity, entt::forward_as_meta(stream));
        return;
    }
    const serialization::scoped_path_filter filter("component", paths);
    component_type.invoke("component_load"_hs, {}, entity, entt::forward_as_meta(stream));
}

auto save_edited_state(entt::handle entity, const entt::meta_type& component_type, const hpp::uuid& script_slot)
    -> std::string
{
    return script_slot.is_nil() ? prefab_override_context::save_component_state(entity, component_type)
                                : save_script_values(entity, find_script(entity, script_slot));
}

void load_edited_state(entt::handle entity,
                       const entt::meta_type& component_type,
                       const hpp::uuid& script_slot,
                       const std::string& state)
{
    if(script_slot.is_nil())
    {
        load_component_state(entity, component_type, state);
        return;
    }
    const auto script = find_script(entity, script_slot);
    if(load_script_values(state, entity, script))
    {
        // At once, as after any other edit of its values: while the game runs nothing validates what a load marked.
        engine::context().get_cached<script_system>().validate_script(entity, script);
    }
}

entity_component_state_action_t::entity_component_state_action_t(entt::handle ent,
                                                                 const entt::meta_type& ctype,
                                                                 std::string before)
    : entity_component_state_action_t(ent, ctype, {}, std::move(before), {}, {})
{
}

entity_component_state_action_t::entity_component_state_action_t(entt::handle ent,
                                                                 const entt::meta_type& ctype,
                                                                 const hpp::uuid& slot,
                                                                 std::string before,
                                                                 std::string row_path,
                                                                 std::string pretty_row_path)
    : entity(entt::make_uhandle(ent)),
      component_type(ctype),
      script_slot(slot),
      state_before(std::move(before)),
      state_after(save_edited_state(ent, ctype, slot)),
      override_path(std::move(row_path)),
      pretty_override_path(std::move(pretty_row_path))
{
    name = "Edit " + entt::get_pretty_name(component_type);
}

void entity_component_state_action_t::do_action()
{
    auto ent = entity.resolve();
    if(!ent || state_before.empty() || state_after.empty())
    {
        return;
    }
    if(!is_edit_live)
    {
        load_edited_state(ent, component_type, script_slot, state_after);
    }
    is_edit_live = false;
    prefab_record = override_path.empty()
                        ? prefab_override_context::mark_changed_properties(ent, component_type, state_before)
                        : prefab_override_context::mark_path_changed(ent, component_type, override_path, pretty_override_path);
}

void entity_component_state_action_t::undo_action()
{
    auto ent = entity.resolve();
    if(!ent || state_before.empty() || state_after.empty())
    {
        return;
    }
    load_edited_state(ent, component_type, script_slot, state_before);
    prefab_override_context::restore_overrides(prefab_record);
    prefab_record = {};
}

auto entity_component_state_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    // A drag over a row is one undo step: frames of it edit the same row of the same component of the same entity.
    // An edit of another row is a step of its own, with the override it records.
    const auto& prior = static_cast<const entity_component_state_action_t&>(previous);
    return prior.entity.registry == entity.registry && prior.entity.uuid == entity.uuid &&
           prior.component_type == component_type && prior.script_slot == script_slot &&
           prior.override_path == override_path;
}

void entity_component_state_action_t::merge_with(const editing_action_t& previous)
{
    // The merged step undoes to where the earliest one began, overrides included: later frames found them recorded.
    const auto& prior = static_cast<const entity_component_state_action_t&>(previous);
    state_before = prior.state_before;
    prefab_record = prior.prefab_record;
}

auto entity_component_state_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && component_type;
}

void entity_component_state_action_t::draw_in_inspector(rtti::context& ctx)
{
}

entity_reset_script_component_action_t::entity_reset_script_component_action_t(entt::handle ent,
                                                                               const hpp::uuid& script_slot)
    : entity(entt::make_uhandle(ent)), slot(script_slot)
{
    name = "Reset Script Component";
}

void entity_reset_script_component_action_t::do_action()
{
    auto ent = entity.resolve();
    auto* script_comp = ent ? ent.try_get<script_component>() : nullptr;
    if(script_comp == nullptr)
    {
        return;
    }
    const auto script_obj = script_comp->get_script_component_by_slot(slot);
    if(!script_obj.pinned)
    {
        return;
    }
    index = find_script_index(*script_comp, slot);
    const auto script_type = script_obj.pinned->get_object().get_type();
    const auto component_type = entt::resolve<script_component>();
    const auto state_before = prefab_override_context::save_component_state(ent, component_type);
    script_before = {};
    save_to_stream(script_before, ent, script_obj);

    script_comp->remove_script_component(script_obj.pinned->get_object());
    script_comp->process_pending_deletions();
    script_component::script_object defaults(script_type.new_instance());
    defaults.slot = slot;
    const auto inserted = script_comp->insert_script_component(defaults, index);

    prefab_record = prefab_override_context::mark_changed_properties(ent, component_type, state_before);
    // After the overrides are marked: values OnValidate derives are derived again at load, not overrides.
    engine::context().get_cached<script_system>().validate_script(ent, inserted);
}

void entity_reset_script_component_action_t::undo_action()
{
    auto ent = entity.resolve();
    auto* script_comp = ent ? ent.try_get<script_component>() : nullptr;
    if(script_comp == nullptr || script_before.str().empty())
    {
        return;
    }
    if(auto reset = script_comp->get_script_component_by_slot(slot); reset.pinned)
    {
        script_comp->remove_script_component(reset.pinned->get_object());
        script_comp->process_pending_deletions();
    }
    script_component::script_object restored;
    script_before.seekg(0);
    if(load_from_stream(script_before, ent, restored) && restored.pinned)
    {
        script_comp->insert_script_component(restored, index);
    }
    prefab_override_context::restore_overrides(prefab_record);
    prefab_record = {};
}

auto entity_reset_script_component_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    return false;
}

auto entity_reset_script_component_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && ent.all_of<script_component>() && !slot.is_nil();
}

void entity_reset_script_component_action_t::draw_in_inspector(rtti::context& ctx)
{
}

auto entity_subtree_snapshot::capture(entt::handle root_entity) -> entity_subtree_snapshot
{
    animation_entity_preview::stop_all();
    entity_subtree_snapshot snapshot;
    collect_subtree_uuid_preorder(static_cast<entt::const_handle>(root_entity), snapshot.subtree_uuids);
    if(snapshot.subtree_uuids.empty())
    {
        return {};
    }
    std::stringstream stream;
    {
        serialization::scoped_output_format binary(serialization::output_format::binary);
        save_to_stream(stream, static_cast<entt::const_handle>(root_entity));
    }
    snapshot.serialized = stream.str();
    snapshot.root = entt::make_uhandle(root_entity);
    const auto& transform = root_entity.get<transform_component>();
    if(auto parent_entity = transform.get_parent())
    {
        snapshot.parent = entt::make_uhandle(parent_entity);
    }
    snapshot.sibling_index = transform.get_sibling_index();
    return snapshot;
}

auto entity_subtree_snapshot::restore() const -> entt::handle
{
    if(root.registry == nullptr || serialized.empty())
    {
        return {};
    }
    if(auto current = root.resolve())
    {
        engine::context().get_cached<editing_manager>().forget_entity(current);
        scene::destroy_entity(current);
    }
    auto restored = restore_root_from_serialized_subtree(*root.registry, serialized);
    if(!restored)
    {
        return {};
    }
    size_t next_uid = 0;
    apply_subtree_uuid_preorder(restored, subtree_uuids, next_uid);
    auto& transform = restored.get<transform_component>();
    if(auto parent_entity = parent.resolve())
    {
        transform.set_parent(parent_entity, false);
    }
    transform.set_sibling_index(sibling_index);
    return restored;
}

} // namespace unravel

namespace unravel
{
namespace
{

/// Loads the script a per-script save wrote into @p out, to read its type; false when it does not load.
auto load_script_object(entt::handle entity, const std::string& saved, script_component::script_object& out) -> bool
{
    std::stringstream stream(saved);
    return load_from_stream(stream, entity, out) && out.pinned != nullptr;
}

} // namespace

entity_load_script_values_action_t::entity_load_script_values_action_t(entt::handle ent,
                                                                       const hpp::uuid& script_slot,
                                                                       std::string script_values)
    : entity(entt::make_uhandle(ent)), slot(script_slot), values(std::move(script_values))
{
    name = "Paste Script Values";
}

void entity_load_script_values_action_t::do_action()
{
    auto ent = entity.resolve();
    auto* scripts = ent ? ent.try_get<script_component>() : nullptr;
    if(scripts == nullptr)
    {
        return;
    }
    const auto current = scripts->get_script_component_by_slot(slot);
    script_component::script_object pasted;
    if(!current.pinned || !load_script_object(ent, values, pasted) ||
       pasted.pinned->get_object().get_type().get_fullname() != current.pinned->get_object().get_type().get_fullname())
    {
        return;
    }
    // The copy loaded above only checks the type; the script that takes the slot is loaded afresh.
    const auto component_type = entt::resolve<script_component>();
    const auto state_before = prefab_override_context::save_component_state(ent, component_type);
    script_before = save_script_values(ent, current);
    index = find_script_index(*scripts, slot);
    if(replace_script(ent, *scripts, slot, index, values))
    {
        prefab_record = prefab_override_context::mark_changed_properties(ent, component_type, state_before);
    }
}

void entity_load_script_values_action_t::undo_action()
{
    auto ent = entity.resolve();
    auto* scripts = ent ? ent.try_get<script_component>() : nullptr;
    if(scripts == nullptr || script_before.empty())
    {
        return;
    }
    replace_script(ent, *scripts, slot, index, script_before);
    prefab_override_context::restore_overrides(prefab_record);
    prefab_record = {};
}

auto entity_load_script_values_action_t::is_mergeable(const editing_action_t& previous) const -> bool
{
    return false;
}

auto entity_load_script_values_action_t::is_valid() const -> bool
{
    auto ent = entity.resolve();
    return ent.valid() && ent.all_of<script_component>() && !slot.is_nil();
}

void entity_load_script_values_action_t::draw_in_inspector(rtti::context& ctx)
{
}

} // namespace unravel
