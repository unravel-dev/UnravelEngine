#include "entity.hpp"

#include <chrono>
#include <serialization/archives/yaml.hpp>
#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/document_archive.h>
#include <serialization/name_index.h>
#include <filesystem/file_istream.h>
#include <serialization/serialization.h>
#include "components/all_components.h"
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_writer.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/ui/ecs/systems/ui_system.h>
#include <engine/meta/core/common/basetypes.hpp>

#include "entt/entity/fwd.hpp"
#include "logging/logging.h"
#include "reflection/reflection.h"
#include "uuid/generate_uuid.h"
#include <version/version.h>

#include <algorithm>
#include <array>
#include <bitset>
#include <charconv>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <hpp/optional.hpp>
#include <hpp/string_view.hpp>
#include <hpp/utility.hpp>
#include <sstream>
#include <utility>

namespace unravel
{

auto const_handle_cast(entt::const_handle chandle) -> entt::handle
{
    entt::handle handle(*const_cast<entt::handle::registry_type*>(chandle.registry()), chandle.entity());
    return handle;
}


auto as_span(const std::vector<entity_data<entt::handle>>& entities) -> hpp::span<const entt::handle>
{
    // pointer to the first entity_data
    auto* base = entities.data();

    // entity_data is just a tag type around entt::handle, so they must have the same size
    static_assert(sizeof(entity_data<entt::handle>) == sizeof(entt::handle), "entity_data<entt::handle> and entt::handle must have the same size");
    static_assert(alignof(entity_data<entt::handle>) == alignof(entt::handle), "entity_data<entt::handle> and entt::handle must have the same alignment");
    // compute the address of the first entt::handle
    auto* first_handle = reinterpret_cast<const entt::handle*>(base);

    // build a span over all of them
    hpp::span<const entt::handle> handles{first_handle, entities.size()};
    return handles;
}

thread_local load_context* load_ctx_ptr{};
thread_local save_context* save_ctx_ptr{};
thread_local post_load_callbacks* post_load_callbacks_ptr{};

auto push_load_context(entt::registry& registry) -> bool
{
    if(load_ctx_ptr)
    {
        return false;
    }
    load_ctx_ptr = new load_context();
    load_ctx_ptr->reg = &registry;
    return true;
}

void pop_load_context(bool push_result)
{
    if(push_result && load_ctx_ptr)
    {
        auto entities = std::move(load_ctx_ptr->entities);
        delete load_ctx_ptr;
        load_ctx_ptr = {};


        if(!entities.empty())
        {   
            auto callbacks = get_post_load_callbacks();
            if(callbacks && callbacks->callback)
            {
                callbacks->callback(as_span(entities));
            } 
        }

    }
}

auto get_load_context() -> load_context&
{
    assert(load_ctx_ptr);
    return *load_ctx_ptr;
}

void push_on_load_callbacks(const post_load_callbacks& callbacks)
{
    if(post_load_callbacks_ptr)
    {
        return;
    }
    post_load_callbacks_ptr = new post_load_callbacks(callbacks);
}
void pop_on_load_callbacks()
{
    if(post_load_callbacks_ptr)
    {
        delete post_load_callbacks_ptr;
        post_load_callbacks_ptr = {};
    }
}

auto get_post_load_callbacks() -> const post_load_callbacks*
{
    return post_load_callbacks_ptr;
}

auto push_save_context() -> bool
{
    if(save_ctx_ptr)
    {
        return false;
    }
    save_ctx_ptr = new save_context();

    return true;
}

void pop_save_context(bool push_result)
{
    if(push_result && save_ctx_ptr)
    {
        delete save_ctx_ptr;
        save_ctx_ptr = {};
    }
}


auto get_save_context() -> save_context&
{
    assert(save_ctx_ptr);
    return *save_ctx_ptr;
}

auto try_get_save_context() -> save_context*
{
    return save_ctx_ptr;
}

auto begin_component_save(entt::const_handle source) -> bool
{
    const bool pushed = push_save_context();
    if(pushed)
    {
        get_save_context().save_source = source;
    }
    return pushed;
}

void end_component_save(bool began)
{
    pop_save_context(began);
}

auto begin_component_load(entt::handle target) -> bool
{
    return target.registry() != nullptr && push_load_context(*target.registry());
}

void end_component_load(bool began)
{
    pop_load_context(began);
}

auto try_get_load_context() -> load_context*
{
    return load_ctx_ptr;
}

auto instance_path_between(entt::handle outer_root, entt::handle inner_root, std::vector<hpp::uuid>& out) -> bool
{
    out.clear();
    if(!outer_root || !inner_root)
    {
        return false;
    }
    if(outer_root == inner_root)
    {
        return true;
    }

    std::vector<hpp::uuid> reversed;
    auto current = inner_root;
    while(current && current != outer_root)
    {
        if(const auto* prefab_comp = current.try_get<prefab_component>())
        {
            if(prefab_comp->instance_id.is_nil())
            {
                return false;
            }
            reversed.push_back(prefab_comp->instance_id);
        }
        const auto* trans_comp = current.try_get<transform_component>();
        current = trans_comp != nullptr ? trans_comp->get_parent() : entt::handle{};
    }
    if(current != outer_root)
    {
        return false;
    }

    out.assign(reversed.rbegin(), reversed.rend());
    return true;
}

namespace
{
/// Statements replays on this thread have dropped as stale; see get_dropped_stale_statement_count.
thread_local uint64_t dropped_stale_statements{};

/// Calls fn(ancestor_root, chain) for every instance root above `root`, nearest first, with
/// the slot chain from that ancestor down to root. Stops at the first ancestor that cannot
/// address root - an unnamed instance in between - because nothing above it can either.
template<typename Fn>
void for_each_addressing_ancestor(entt::handle root, Fn&& fn)
{
    const auto* trans_comp = root.try_get<transform_component>();
    auto current = trans_comp != nullptr ? trans_comp->get_parent() : entt::handle{};
    std::vector<hpp::uuid> chain;
    while(current)
    {
        if(current.all_of<prefab_component>())
        {
            if(!instance_path_between(current, root, chain))
            {
                return;
            }
            fn(current, chain);
        }
        const auto* parent_trans = current.try_get<transform_component>();
        current = parent_trans != nullptr ? parent_trans->get_parent() : entt::handle{};
    }
}

/// Calls fn(nested_root, chain) for every named instance root nested under `node` at any
/// depth, with the slot chain from the walk's root to it. Does not descend into an unnamed
/// one: nothing below it can be addressed from above.
template<typename Fn>
void for_each_addressable_nested_root(entt::handle node, std::vector<hpp::uuid>& chain, Fn&& fn)
{
    const auto* trans_comp = node.try_get<transform_component>();
    if(trans_comp == nullptr)
    {
        return;
    }
    for(auto child : trans_comp->get_children())
    {
        if(const auto* nested_prefab = child.try_get<prefab_component>())
        {
            if(nested_prefab->instance_id.is_nil())
            {
                continue;
            }
            chain.push_back(nested_prefab->instance_id);
            fn(child, chain);
            for_each_addressable_nested_root(child, chain, fn);
            chain.pop_back();
            continue;
        }
        for_each_addressable_nested_root(child, chain, fn);
    }
}
} // namespace

auto collect_statements_about(entt::handle root) -> statements_about_instance
{
    statements_about_instance out;
    if(!root)
    {
        return out;
    }
    if(const auto* own = root.try_get<prefab_component>())
    {
        out.local = own->local.direct();
    }
    for_each_addressing_ancestor(root,
                                 [&out](entt::handle ancestor, const std::vector<hpp::uuid>& chain)
                                 {
                                     const auto& ancestor_prefab = ancestor.get<prefab_component>();
                                     out.stated.merge(ancestor_prefab.from_document.at(chain));
                                     out.local.merge(ancestor_prefab.local.at(chain));
                                 });
    return out;
}

auto collect_replay_statements(entt::handle root) -> replay_statements
{
    replay_statements out;
    if(!root)
    {
        return out;
    }
    if(const auto* own = root.try_get<prefab_component>())
    {
        out.local.merge(own->local);
    }
    for_each_addressing_ancestor(root,
                                 [&out](entt::handle ancestor, const std::vector<hpp::uuid>& chain)
                                 {
                                     const auto& ancestor_prefab = ancestor.get<prefab_component>();
                                     out.stated.merge(ancestor_prefab.from_document.rebased(chain));
                                     out.local.merge(ancestor_prefab.local.rebased(chain));
                                 });
    std::vector<hpp::uuid> chain;
    for_each_addressable_nested_root(root,
                                     chain,
                                     [&out](entt::handle nested, const std::vector<hpp::uuid>& path)
                                     {
                                         out.local.merge(nested.get<prefab_component>().local.prefixed(path));
                                     });
    return out;
}

auto get_dropped_stale_statement_count() -> uint64_t
{
    return dropped_stale_statements;
}

auto fold_document_statements(entt::handle root) -> prefab_statements
{
    prefab_statements out;
    if(!root)
    {
        return out;
    }
    if(const auto* own = root.try_get<prefab_component>())
    {
        out.merge(own->from_document);
        // What the root's own list states about nested content - an authoring root's adopted
        // list. Its entries about the root's direct content are content, not statements.
        out.merge(own->local.nested_only());
    }
    std::vector<hpp::uuid> chain;
    for_each_addressable_nested_root(root,
                                     chain,
                                     [&out](entt::handle nested, const std::vector<hpp::uuid>& path)
                                     {
                                         out.merge(nested.get<prefab_component>().local.prefixed(path));
                                     });
    return out;
}

void clear_local_statements_below(entt::handle root)
{
    if(!root)
    {
        return;
    }
    std::vector<hpp::uuid> chain;
    for_each_addressable_nested_root(root,
                                     chain,
                                     [](entt::handle nested, const std::vector<hpp::uuid>&)
                                     {
                                         nested.get<prefab_component>().local.clear();
                                     });
}

void re_home_document_statements(entt::handle root)
{
    if(!root)
    {
        return;
    }
    auto* own = root.try_get<prefab_component>();
    if(own == nullptr)
    {
        return;
    }
    prefab_statements pool = own->from_document;
    pool.merge(own->local.nested_only());
    std::vector<hpp::uuid> chain;
    for_each_addressable_nested_root(root,
                                     chain,
                                     [&pool](entt::handle nested, const std::vector<hpp::uuid>& path)
                                     {
                                         nested.get<prefab_component>().local.merge(pool.at(path));
                                     });
    own->from_document.clear();
    own->local = own->local.direct();
}

/**
 * @brief Every removal stated about content under `root`, relative to root: here, by the
 *        documents above, and by root's own document as last replayed.
 */
auto collect_replay_removals(entt::handle root) -> prefab_statements
{
    prefab_statements out;
    if(!root)
    {
        return out;
    }
    const auto replay = collect_replay_statements(root);
    out.merge(replay.stated);
    out.merge(replay.local);
    if(const auto* own = root.try_get<prefab_component>())
    {
        out.merge(own->from_document);
    }
    return out;
}

/**
 * @brief Converts override state from records in the released format.
 *
 * Such a record carried one instance's flat override set and removed entities - all of it the
 * scene's, there being no nesting to attribute anything to. They become the root's local list.
 */
void convert_legacy_override_state(entt::registry& registry, entt::handle document_root, const hpp::uuid& document_uid)
{
    (void)document_root;
    (void)document_uid;
    auto& load_ctx = get_load_context();
    for(auto& [entity_id, legacy] : load_ctx.legacy_overrides)
    {
        entt::handle entity{registry, entity_id};
        if(!entity || !entity.all_of<prefab_component>())
        {
            continue;
        }
        auto& prefab_comp = entity.get<prefab_component>();
        for(const auto& entry : legacy.property_overrides)
        {
            prefab_comp.local.overrides.insert(entry);
        }
        for(const auto& removed : legacy.removed_entities)
        {
            prefab_comp.local.removed_entities.insert({{}, removed});
        }
    }
    load_ctx.legacy_overrides.clear();
}

namespace
{
/// What an override on a script named before scripts were named by slot looks like:
/// "script_component/script_components[<position>]/...".
constexpr hpp::string_view POSITIONAL_SCRIPT_PREFIX = "script_component/script_components[";

/// The position such an override names, and where the rest of its path starts.
auto parse_script_position(hpp::string_view component_path, size_t& position, size_t& rest) -> bool
{
    if(!component_path.starts_with(POSITIONAL_SCRIPT_PREFIX))
    {
        return false;
    }
    const auto digits_begin = component_path.data() + POSITIONAL_SCRIPT_PREFIX.size();
    const auto digits_end = component_path.data() + component_path.size();
    const auto [last, error] = std::from_chars(digits_begin, digits_end, position);
    if(error != std::errc{} || last == digits_begin || last == digits_end || *last != ']')
    {
        return false;
    }
    rest = static_cast<size_t>(last - component_path.data()) + 1;
    return true;
}

/// The entity a statement on `holder` is about: its instance, reached by the slot chain, then
/// the entity by prefab uid.
auto find_statement_target(entt::handle holder, const std::vector<hpp::uuid>& instance_path, const hpp::uuid& entity_uuid)
    -> entt::handle
{
    entt::handle instance_root = instance_path.empty() ? holder : entt::handle{};
    if(!instance_root)
    {
        std::vector<hpp::uuid> chain;
        for_each_addressable_nested_root(holder,
                                         chain,
                                         [&](entt::handle nested_root, const std::vector<hpp::uuid>& nested_chain)
                                         {
                                             if(!instance_root && nested_chain == instance_path)
                                             {
                                                 instance_root = nested_root;
                                             }
                                         });
    }
    return instance_root ? scene::find_entity_by_prefab_uuid(instance_root, entity_uuid) : entt::handle{};
}

/// Renames one list's script overrides from the script's position to its slot. The position was
/// the script's place in its entity's list when the override was recorded; the slot of the script
/// in that place now is what the override meant. One that no longer resolves stays as it is.
void convert_positional_script_overrides(entt::handle holder, prefab_statements& statements)
{
    std::vector<std::pair<prefab_property_override_data, prefab_property_override_data>> renames;
    for(const auto& override_data : statements.overrides)
    {
        size_t position{};
        size_t rest{};
        if(!parse_script_position(override_data.component_path, position, rest))
        {
            continue;
        }
        const auto target = find_statement_target(holder, override_data.instance_path, override_data.entity_uuid);
        const auto* scripts = target ? target.try_get<script_component>() : nullptr;
        if(scripts == nullptr || position >= scripts->get_script_components().size())
        {
            continue;
        }
        auto renamed = override_data;
        renamed.component_path = "script_component/script_components[" +
                                 hpp::to_string(scripts->get_script_components()[position].slot) + "]" +
                                 override_data.component_path.substr(rest);
        renames.emplace_back(override_data, std::move(renamed));
    }
    for(auto& [from, to] : renames)
    {
        statements.overrides.erase(from);
        statements.overrides.insert(std::move(to));
    }
}

/// Converts the script overrides of every instance at or under `root` - done once a document
/// has loaded, when the scripts they name are there to be asked.
void convert_positional_script_overrides_under(entt::handle root)
{
    if(!root)
    {
        return;
    }
    if(auto* prefab_comp = root.try_get<prefab_component>())
    {
        convert_positional_script_overrides(root, prefab_comp->local);
        convert_positional_script_overrides(root, prefab_comp->from_document);
    }
    if(const auto* trans_comp = root.try_get<transform_component>())
    {
        for(auto child : trans_comp->get_children())
        {
            convert_positional_script_overrides_under(child);
        }
    }
}
} // namespace
scoped_instance_frame::scoped_instance_frame()
{
    get_load_context().instance_stack.emplace_back();
}

scoped_instance_frame::~scoped_instance_frame()
{
    auto& stack = get_load_context().instance_stack;
    if(!stack.empty())
    {
        stack.pop_back();
    }
}


void record_nested_instance(entt::handle obj,
                            load_context::instance_frame& frame,
                            std::vector<hpp::uuid> path);

/**
 * @brief Records one nested instance's entities so the containing document can address them.
 *
 * Stops at a deeper instance and gives that one its own scope, because its entities are keyed
 * in yet another asset's uid space.
 */
void collect_scope_contents(entt::handle obj,
                            load_context::instance_frame& frame,
                            load_context::instance_frame::nested_scope& scope,
                            const std::vector<hpp::uuid>& path,
                            bool is_scope_root)
{
    if(!obj)
    {
        return;
    }

    if(!is_scope_root && obj.all_of<prefab_component>())
    {
        record_nested_instance(obj, frame, path);
        return;
    }

    if(auto* id_comp = obj.try_get<prefab_id_component>())
    {
        id_comp->generate_if_nil();
        scope.by_prefab_uid[id_comp->id] = obj;
    }

    if(is_scope_root)
    {
        // Entities removed from this instance - here, or by a document above the one being
        // loaded. A null entry: the document's record for it is skipped, not resurrected.
        for(const auto& removed : frame.removals.removed_entities)
        {
            if(removed.instance_path == path)
            {
                scope.by_prefab_uid[removed.id] = {};
            }
        }
    }

    if(auto* trans_comp = obj.try_get<transform_component>())
    {
        for(auto child : trans_comp->get_children())
        {
            collect_scope_contents(child, frame, scope, path, false);
        }
    }
}

/**
 * @brief Gives a live nested instance a scope the containing document can address.
 *
 * An unnamed instance - placed here by hand, or a clone - is not mapped at all: no document
 * addresses it, its content is its own, and nothing removes it but the user.
 */
void record_nested_instance(entt::handle obj,
                            load_context::instance_frame& frame,
                            std::vector<hpp::uuid> path)
{
    if(!obj)
    {
        return;
    }

    const auto* prefab_comp = obj.try_get<prefab_component>();
    if(prefab_comp == nullptr || prefab_comp->instance_id.is_nil())
    {
        return;
    }

    path.push_back(prefab_comp->instance_id);

    auto& scope = frame.nested_scopes[path];
    scope.root = obj;

    for(const auto& removed : frame.removals.removed_instances)
    {
        if(removed.instance_path != path)
        {
            continue;
        }
        auto removed_path = path;
        removed_path.push_back(removed.id);
        frame.removed_instance_paths.insert(std::move(removed_path));
    }

    collect_scope_contents(obj, frame, scope, path, true);
}

void add_to_uid_mapping_impl(entt::handle obj, load_context::instance_frame& frame, bool is_instance_root)
{
    if(!obj)
    {
        return;
    }

    // A descendant that is itself an instance root belongs to a different asset, keyed in
    // that asset's uid space. It gets a scope of its own so the document's records for it
    // land on the right instance rather than on whichever entity happens to share a uid.
    if(!is_instance_root && obj.all_of<prefab_component>())
    {
        record_nested_instance(obj, frame, {});
        return;
    }

    if(auto* id_comp = obj.try_get<prefab_id_component>())
    {
        id_comp->generate_if_nil();
        frame.mapping_by_prefab_uid[id_comp->id].handle = obj;
    }

    if(is_instance_root)
    {
        // Removals about this instance's own direct content. A null mapping entry: the
        // document's record for it is skipped, not resurrected.
        for(const auto& removed : frame.removals.removed_entities)
        {
            if(removed.instance_path.empty())
            {
                frame.mapping_by_prefab_uid[removed.id].handle = {};
            }
        }
        for(const auto& removed : frame.removals.removed_instances)
        {
            if(removed.instance_path.empty())
            {
                frame.removed_instance_paths.insert({removed.id});
            }
        }
    }

    if(auto* trans_comp = obj.try_get<transform_component>())
    {
        for(auto child : trans_comp->get_children())
        {
            add_to_uid_mapping_impl(child, frame, false);
        }
    }
}

/**
 * @brief Records the existing instance subtree so its records can be matched to it.
 *
 * Fills the innermost instance frame, so an entity resolves within the instance it belongs
 * to rather than against every instance in the scene.
 */
void add_to_uid_mapping(entt::handle& obj)
{
    if(!obj)
    {
        return;
    }

    auto* frame = get_load_context().current_instance();
    if(frame == nullptr)
    {
        // Nothing to match against: entities will be created rather than resolved.
        return;
    }

    frame->root = obj;
    frame->removals = collect_replay_removals(obj);
    add_to_uid_mapping_impl(obj, *frame, true);
}

/// Disposes of instance entities the records never claimed - i.e. entities deleted from
/// the prefab since this instance was made. Operates on the innermost frame only.
void cleanup_uid_mapping()
{
    // Unconsumed load stubs. They were never visible to gameplay, so they must not
    // produce pre-destroy notifications on the way out.
    scene::scoped_destroy_suppression no_pre_destroy;

    auto& load_ctx = get_load_context();
    auto* frame = load_ctx.current_instance();
    if(frame == nullptr)
    {
        return;
    }

    for(auto& [uid, mapping] : frame->mapping_by_prefab_uid)
    {
        if(mapping.consumed() || !mapping.handle)
        {
            continue;
        }

        // Unmentioned is a deletion only for this document's own content. An entity another
        // document introduced here - an outer one adding under this instance - carries that
        // document's name, and one the user made carries none; neither is this document's to
        // remove.
        const auto* id_comp = mapping.handle.try_get<prefab_id_component>();
        if(id_comp != nullptr && id_comp->document != load_ctx.document_uid)
        {
            continue;
        }

        scene::destroy_entity(mapping.handle);
    }

    // Named by the document: decided exactly, one instance at a time. No record addressed it
    // means the author removed that instance. Ordered by path, so an outer instance goes before
    // anything nested inside it and the inner handles are already invalid by the time they come
    // up.
    for(auto& [path, scope] : frame->nested_scopes)
    {
        if(scope.consumed || !scope.root)
        {
            continue;
        }

        // Unmentioned is only a deletion for a slot this document placed. An instance an outer
        // document added here is named by that document, one the user added is not named at
        // all - and neither is this document's to remove. The slot says whose it is.
        const auto* nested_prefab = scope.root.try_get<prefab_component>();
        if(nested_prefab == nullptr || nested_prefab->instance_document != load_ctx.document_uid)
        {
            continue;
        }

        scene::destroy_entity(scope.root);
    }
}

/**
 * @brief Attributes prefab ids from a file in the released format, which named no document.
 *
 * The only reading its writer could have meant: what sits directly under a root is that root's
 * document's; what sits under an instance is that instance's asset's. Touches nil documents
 * only, so an entity already attributed - by an earlier pass, or a newer file - is left alone.
 */
void qualify_legacy_prefab_ids(entt::handle obj, hpp::uuid owner_document, bool is_walk_root)
{
    if(!obj)
    {
        return;
    }
    (void)is_walk_root;

    if(const auto* prefab_comp = obj.try_get<prefab_component>())
    {
        owner_document = prefab_comp->source.uid();
    }

    if(auto* id_comp = obj.try_get<prefab_id_component>(); id_comp != nullptr && id_comp->document.is_nil())
    {
        id_comp->document = owner_document;
    }

    if(auto* trans_comp = obj.try_get<transform_component>())
    {
        for(auto child : trans_comp->get_children())
        {
            qualify_legacy_prefab_ids(child, owner_document, false);
        }
    }
}

namespace
{
/// Defined further down, next to the other nesting walkers.
void collect_nested_instance_roots(entt::handle obj, std::vector<entt::handle>& out, bool is_subtree_root);
void reconcile_cloned_slots(entt::handle obj, std::vector<hpp::uuid> instance_chain);
} // namespace

/**
 * @brief Settles the identities a prefab document needs, before any of it is written.
 *
 * Two of them, and both have to happen up front rather than as each entity is reached: an
 * entity's record is written after its parent's, so anything recorded on the parent while
 * walking the children lands in the file a version late.
 *
 * - Every nested instance gets a slot if it has none, named after this document. That is the
 *   moment a slot in this file comes into existence, including for instances added or cloned
 *   in since the last write. Deliberately not done on load: an id the file does not carry
 *   would differ between instances of it, and every instance has to agree with the document
 *   about which slot is which.
 *
 * - Every other entity gets a prefab id if it has none, and its document settled: whatever a
 *   nested instance between here and the save root supplied keeps that asset's name;
 *   everything else - new, the user's, or carried in from a document outside this one - is
 *   this document's content now, which is what writing it into this file means. The name is
 *   what lets a nested asset's sync leave this document's additions inside it alone.
 */
void prepare_prefab_identity(entt::handle obj,
                             entt::handle enclosing_instance,
                             bool is_subtree_root,
                             std::vector<hpp::uuid> document_chain)
{
    if(!obj)
    {
        return;
    }

    auto* save_ctx = try_get_save_context();
    const hpp::uuid document_uid = save_ctx != nullptr ? save_ctx->document_uid : hpp::uuid{};

    const auto settle_entity_identity = [&](entt::handle entity)
    {
        auto& id_comp = entity.get_or_emplace<prefab_id_component>();
        id_comp.generate_if_nil();
        const bool supplied_by_nested =
            std::find(document_chain.begin(), document_chain.end(), id_comp.document) != document_chain.end();
        if(!supplied_by_nested && !document_uid.is_nil())
        {
            id_comp.document = document_uid;
        }
    };

    if(is_subtree_root)
    {
        // The document's own root, whether a plain entity or the instance being re-saved as
        // its own document.
        settle_entity_identity(obj);
    }
    else if(auto* prefab_comp = obj.try_get<prefab_component>())
    {
        // A slot is named by the document that placed it, and an unnamed instance anywhere
        // under the save root was placed by this document: the nested assets name their own
        // slots at their own save, so anything still unnamed here is this document's addition.
        if(prefab_comp->instance_id.is_nil())
        {
            prefab_comp->instance_id = generate_uuid();
            prefab_comp->instance_document = document_uid;
        }

        enclosing_instance = obj;
        document_chain.push_back(prefab_comp->source.uid());
    }
    else
    {
        settle_entity_identity(obj);
    }

    if(auto* trans_comp = obj.try_get<transform_component>())
    {
        for(auto child : trans_comp->get_children())
        {
            prepare_prefab_identity(child, enclosing_instance, false, document_chain);
        }
    }
}

auto is_parent(entt::const_handle potential_parent, entt::const_handle child) -> bool
{
    // A link that names no entity has no registry to ask either.
    if(!potential_parent || !child)
    {
        return false;
    }
    // Traverse up the hierarchy from `child`
    while(true)
    {
        // Access the transform component once per entity
        const auto* transform = child.try_get<transform_component>();
        if(!transform)
        {
            return false; // Reached the root without finding `potential_parent`
        }
        auto parent = transform->get_parent();
        if(!parent)
        {
            return false;
        }

        if(parent == potential_parent)
        {
            return true; // Found the parent relationship
        }

        child = parent; // Move up the hierarchy
    }
}
auto find_root(entt::const_handle e) -> entt::const_handle
{
    // Loop to find the root entity
    while(true)
    {
        // Access the `transform_component` once
        const auto* transform = e.try_get<transform_component>();
        if(!transform || !transform->get_parent())
        {
            break; // If no parent, we are at the root
        }
        e = transform->get_parent(); // Move to the parent entity
    }
    return e; // Root entity
}

auto are_related(entt::const_handle lhs, entt::const_handle rhs) -> bool
{
    return find_root(lhs) == find_root(rhs);
}

enum entity_flags
{
    none,
    resolve_with_existing,
    resolve_with_loaded,
};

auto push_entity_path(entt::const_handle obj) -> bool
{
    auto ctx = serialization::get_path_context();
    if(ctx)
    {
        if(auto id = obj.try_get<prefab_id_component>())
        {
            ctx->push_segment(id->id.to_string());
            return true;
        }
    }
    return false;
}

void pop_entity_path(bool pushed)
{
    auto ctx = serialization::get_path_context();
    if(pushed && ctx)
    {
        ctx->pop_segment();
    }
}

} // namespace unravel

using namespace unravel;

namespace ser20
{

template<typename Archive>
void save_entity_id(Archive& ar, const entt::const_handle& obj)
{
    entt::handle::entity_type id = obj.valid() ? obj.entity() : entt::null;
    try_save(ar, ser20::make_nvp("id", id));
}

template<typename Archive>
void save_entity_prefab_uid(Archive& ar, const entt::const_handle& obj)
{
    if(obj)
    {
        auto& id_comp = const_handle_cast(obj).get_or_emplace<prefab_id_component>();
        if(id_comp.id.is_nil())
        {
            // Reached only for an entity the identity pass did not settle; the pass runs over
            // everything under the save root before anything is written.
            id_comp.id = generate_uuid();
            id_comp.document = get_save_context().document_uid;
        }

        try_save(ar, ser20::make_nvp("prefab_uid", id_comp.id));
    }
    else
    {
        try_save(ar, ser20::make_nvp("prefab_uid", hpp::uuid{}));
    }
}

/**
 * @brief Writes which nested instance of the document being saved this entity is.
 *
 * Only nested instance roots have one, so the key is omitted everywhere else rather than
 * writing a nil - a prefab's records are read a great many times and most of them are not
 * instances. An absent key reads back as nil, which is also what a document written before
 * instance ids existed says.
 */
template<typename Archive>
void save_entity_instance_uid(Archive& ar, const entt::const_handle& obj)
{
    if(!obj)
    {
        return;
    }

    const auto* prefab_comp = obj.try_get<prefab_component>();
    if(prefab_comp == nullptr || prefab_comp->instance_id.is_nil())
    {
        return;
    }

    try_save(ar, ser20::make_nvp("instance_uid", prefab_comp->instance_id));
}

/**
 * @brief Writes which nested instance, if any, this entity lives inside.
 *
 * A chain rather than a single id, because at depth the id alone is ambiguous: a prefab
 * containing two instances of B contains two instances of whatever B nests, and those carry
 * the same id. The chain runs outermost-first and stops at the entity being saved, which is
 * the document's own root and belongs to no instance.
 *
 * Absent - the common case, and every entity of a document that nests nothing.
 */
template<typename Archive>
void save_entity_instance_path(Archive& ar, const entt::const_handle& obj)
{
    if(!obj)
    {
        return;
    }

    const auto& save_source = get_save_context().save_source;

    std::vector<hpp::uuid> path;
    const auto* trans_comp = obj.try_get<transform_component>();
    auto current = trans_comp != nullptr ? trans_comp->get_parent() : entt::handle{};

    while(current && current != save_source)
    {
        if(const auto* current_prefab = current.try_get<prefab_component>())
        {
            if(current_prefab->instance_id.is_nil())
            {
                // An unnamed instance somewhere up the chain makes every id below it
                // ambiguous, so the whole path is unusable. Written as absent, which reads
                // back as the pre-instance-id behaviour.
                return;
            }
            path.push_back(current_prefab->instance_id);
        }

        const auto* parent_trans = current.try_get<transform_component>();
        current = parent_trans != nullptr ? parent_trans->get_parent() : entt::handle{};
    }

    if(path.empty())
    {
        return;
    }

    std::reverse(path.begin(), path.end());
    try_save(ar, ser20::make_nvp("instance_path", path));
}

template<typename Archive>
void save_entity_uuid(Archive& ar, const entt::const_handle& obj)
{
    if(obj)
    {
        auto& id_comp = const_handle_cast(obj).get_or_emplace<id_component>();
        id_comp.generate_if_nil();
        try_save(ar, ser20::make_nvp("uid", id_comp.id));
    }
    else
    {
        try_save(ar, ser20::make_nvp("uid", hpp::uuid{}));
    }
}

template<typename Archive>
void save_entity(Archive& ar, const entt::const_handle& obj, entity_flags flags)
{
    auto& save_ctx = get_save_context();
    if(save_ctx.is_saving_to_prefab())
    {
        save_entity_prefab_uid(ar, obj);
        save_entity_instance_uid(ar, obj);
        save_entity_instance_path(ar, obj);
    }
    if(!save_ctx.writes_entity_ids())
    {
        save_entity_uuid(ar, obj);
    }
    else
    {
        save_entity_id(ar, obj);
    }
}

namespace
{

auto is_listed_record(const load_context::record_list& records, entt::entity id) -> bool
{
    return records.ids.count(id) > 0;
}

auto is_listed_record(const load_context::record_list& records, const hpp::uuid& uid) -> bool
{
    return records.uids.count(uid) > 0;
}

/**
 * @brief Whether a reference not mapped yet names an entity already in the registry rather than one the
 *        document makes: in a copy with a record list, any entity it holds no record for; without a list,
 *        what the link's flags say.
 */
template<typename Id>
auto is_resolved_in_registry(const load_context& load_ctx, const Id& id, entity_flags flags) -> bool
{
    if(load_ctx.records.is_set)
    {
        return !is_listed_record(load_ctx.records, id);
    }
    return flags == entity_flags::resolve_with_existing;
}

/// The entity the registry already has under @p id; empty when it has none.
auto find_existing_entity(load_context& load_ctx, entt::entity id) -> entt::handle
{
    entt::handle existing(*load_ctx.reg, id);
    return existing ? existing : entt::handle{};
}

/// The entity the registry already has with @p uid; empty when it has none. The registry is indexed at the
/// first lookup, so a copy with many references to entities outside it costs one pass over the registry.
auto find_existing_entity(load_context& load_ctx, const hpp::uuid& uid) -> entt::handle
{
    if(!load_ctx.existing_by_uid_built)
    {
        auto view = load_ctx.reg->view<id_component>();
        for(auto e : view)
        {
            load_ctx.existing_by_uid.emplace(view.get<id_component>(e).id, e);
        }
        load_ctx.existing_by_uid_built = true;
    }
    const auto it = load_ctx.existing_by_uid.find(uid);
    if(it == load_ctx.existing_by_uid.end())
    {
        return {};
    }
    // Destroyed since the index was built, its id may be reused.
    entt::handle existing(*load_ctx.reg, it->second);
    return existing ? existing : entt::handle{};
}

} // namespace

template<typename Archive>
auto load_entity_from_id(Archive& ar, entt::handle& obj, entity_flags flags) -> bool
{
    entt::handle::entity_type id{};
    bool valid = try_load(ar, ser20::make_nvp("id", id));

    valid &= id != entt::null && id != entt::handle::entity_type(0);
    if(valid)
    {
        auto& load_ctx = get_load_context();
        auto it = load_ctx.mapping_by_eid.find(id);
        if(it != load_ctx.mapping_by_eid.end())
        {
            obj = it->second;
        }
        else if(obj)
        {
            load_ctx.mapping_by_eid[id] = obj;
        }
        else if(is_resolved_in_registry(load_ctx, id, flags))
        {
            obj = find_existing_entity(load_ctx, id);
            if(obj)
            {
                load_ctx.mapping_by_eid[id] = obj;
            }
        }
        else
        {
            obj = entt::handle(*load_ctx.reg, load_ctx.reg->create());
            load_ctx.mapping_by_eid[id] = obj;
        }
    }


    return valid;
}

/**
 * @brief Whether a record belongs to a nested instance that was deleted here.
 *
 * Every prefix counts: deleting an instance deletes what was nested inside it, and the
 * document still carries records for all of it.
 */
auto is_removed_instance_path(const load_context::instance_frame& frame,
                              const std::vector<hpp::uuid>& path) -> bool
{
    if(frame.removed_instance_paths.empty() || path.empty())
    {
        return false;
    }

    std::vector<hpp::uuid> prefix;
    prefix.reserve(path.size());
    for(const auto& segment : path)
    {
        prefix.push_back(segment);
        if(frame.removed_instance_paths.count(prefix) != 0u)
        {
            return true;
        }
    }

    return false;
}


/**
 * @brief Resolves an entity addressed by prefab uid alone: the document's own direct content.
 */
auto resolve_plain_prefab_uid(load_context& load_ctx,
                              load_context::prefab_uid_mapping_t& mapping,
                              entt::handle& obj) -> bool
{
    // Counted only for records. A parent's children list resolves every entity it has too,
    // and counting those would make the asset look like it still contains an entity it
    // dropped.
    if(load_ctx.resolving_record)
    {
        ++mapping.consumed_count;
    }
    obj = mapping.handle;
    return true;
}

template<typename Archive>
auto load_entity_from_prefab_uid(Archive& ar, entt::handle& obj, entity_flags flags) -> bool
{
    hpp::uuid uid;
    try_load(ar, ser20::make_nvp("prefab_uid", uid));


    // Resolved against the innermost instance only. A prefab uid identifies an entity
    // within one prefab asset, so it is meaningful relative to the instance being loaded
    // and nothing wider.
    auto& load_ctx = get_load_context();
    auto* frame = load_ctx.current_instance();
    if(frame == nullptr)
    {
        return false;
    }

    // Nothing nested here, so nothing can be scoped to an instance: the two lookups below
    // would miss on every record. Deleted nested instances count as nested state even though
    // nothing of them is live - their records still carry instance ids, and skipping the
    // instance-id reads here would skip the removed-path check with them, recreating an
    // instance whose only remaining trace is the removal entry.
    if(frame->nested_scopes.empty() && frame->removed_instance_paths.empty())
    {
        auto plain_it = frame->mapping_by_prefab_uid.find(uid);
        if(plain_it == frame->mapping_by_prefab_uid.end())
        {
            return false;
        }
        return resolve_plain_prefab_uid(load_ctx, plain_it->second, obj);
    }

    // A nested instance names itself, so it can be matched exactly - which prefab uids
    // cannot do, since a duplicate or a copy carries the same one.
    hpp::uuid instance_uid;
    try_load(ar, ser20::make_nvp("instance_uid", instance_uid));

    // And an entity inside one says which, so the document can reach into a specific
    // instance instead of every instance of that prefab at once.
    std::vector<hpp::uuid> instance_path;
    try_load(ar, ser20::make_nvp("instance_path", instance_path));

    if(!instance_uid.is_nil())
    {
        auto scope_path = instance_path;
        scope_path.push_back(instance_uid);

        if(is_removed_instance_path(*frame, scope_path))
        {
            // Deleted here. A hit with an empty handle, so the record is skipped instead of
            // creating the instance again.
            obj = {};
            return true;
        }

        auto scope_it = frame->nested_scopes.find(scope_path);
        if(scope_it == frame->nested_scopes.end())
        {
            // The document has a nested instance this one does not: the author added it,
            // most often by duplicating. Refuse the match so the caller falls through to the
            // paths that create it.
            return false;
        }

        if(load_ctx.resolving_record)
        {
            scope_it->second.consumed = true;
        }

        obj = scope_it->second.root;

        // Filtered against its own authoring, like its contents: what the document says
        // about this instance is its override set and its link, not the placement or name
        // the instance has been given here. Its prefab_component is let through regardless -
        // it is that override set, and it loads before anything it has to filter.
        load_ctx.pending_nested_owner = scope_it->second.root;
        return true;
    }

    if(!instance_path.empty())
    {
        if(is_removed_instance_path(*frame, instance_path))
        {
            obj = {};
            return true;
        }

        auto scope_it = frame->nested_scopes.find(instance_path);
        if(scope_it == frame->nested_scopes.end())
        {
            // Content of an instance that is not here yet - it arrives with the instance.
            return false;
        }

        auto entity_it = scope_it->second.by_prefab_uid.find(uid);
        if(entity_it == scope_it->second.by_prefab_uid.end())
        {
            // The document knows an entity inside this instance that the instance does not:
            // one added under it. Created like any other addition.
            return false;
        }

        // May be null, for an entity the instance removed - a hit with an empty handle, so
        // the record is skipped rather than bringing it back.
        obj = entity_it->second;

        // Content this document introduced inside the nested instance - an entity the
        // containing document added under it - is the document's own, not a statement about
        // the nested asset's content. The filter treats its record as content.
        if(obj && load_ctx.resolving_record)
        {
            const auto* id_comp = obj.try_get<prefab_id_component>();
            load_ctx.pending_record_is_own_content = id_comp != nullptr && !id_comp->document.is_nil() &&
                                                     id_comp->document == load_ctx.document_uid;
        }

        // Which instance's authoring this record belongs to, so the filter can let through
        // what that instance overrides and hold back the rest of the snapshot.
        load_ctx.pending_nested_owner = scope_it->second.root;
        return true;
    }

    auto it = frame->mapping_by_prefab_uid.find(uid);
    if(it != frame->mapping_by_prefab_uid.end())
    {
        return resolve_plain_prefab_uid(load_ctx, it->second, obj);
    }

    return false;
}

template<typename Archive>
auto load_entity_from_uuid(Archive& ar, entt::handle& obj, entity_flags flags) -> bool
{
    hpp::uuid uuid;
    if(!try_load(ar, ser20::make_nvp("uid", uuid)))
    {
        return false;
    }
    if(uuid.is_nil())
    {
        return false;
    }
    auto& load_ctx = get_load_context();
    auto it = load_ctx.mapping_by_uid.find(uuid);
    if(it != load_ctx.mapping_by_uid.end())
    {
        obj = it->second;
    }
    else if(obj)
    {
        load_ctx.mapping_by_uid[uuid] = obj;
    }
    else if(is_resolved_in_registry(load_ctx, uuid, flags))
    {
        // An entity the document holds no record for: there or not, the reference is read.
        obj = find_existing_entity(load_ctx, uuid);
        if(obj)
        {
            load_ctx.mapping_by_uid[uuid] = obj;
        }
    }
    else
    {
        obj = entt::handle(*load_ctx.reg, load_ctx.reg->create());
        load_ctx.mapping_by_uid[uuid] = obj;
    }
    return true;
}

template<typename Archive>
void load_entity(Archive& ar, entt::handle& obj, entity_flags flags)
{
    bool valid = false;
    auto& load_ctx = get_load_context();
    if(load_ctx.is_updating_prefab())
    {
        valid = load_entity_from_prefab_uid(ar, obj, flags);
    }
    if(!valid && !load_ctx.reads_entity_ids())
    {
        valid = load_entity_from_uuid(ar, obj, flags);
    }
    if(!valid)
    {
        valid = load_entity_from_id(ar, obj, flags);
    }
    if(!valid)
    {
        obj = {};
    }
}

template<typename Component>
auto should_save_component(const entt::const_handle& obj) -> bool
{
    if constexpr(std::is_same_v<Component, prefab_component>)
    {
        auto& save_ctx = get_save_context();

        // Dropped for the entity this file *defines*. Its prefab_component says it is an
        // instance of some other asset, and baking that into the asset being written would
        // declare this file a variant of that one - a different feature, and not what a
        // "save as prefab" means.
        //
        // Kept for every descendant. A prefab instance nested inside the one being saved is
        // a link to another asset, and dropping it is what flattened nested prefabs into
        // loose entities: the inner asset's edits stopped reaching them, permanently and
        // silently (audit B4).
        if(save_ctx.is_saving_to_prefab() && obj == save_ctx.save_source)
        {
            return false;
        }
    }
    else if constexpr(std::is_same_v<Component, prefab_id_component>)
    {
        // if we are cloning
        // we need to generate a new id for the entity
        auto& save_ctx = get_save_context();
        if(save_ctx.is_cloning())
        {
            if(save_ctx.get_clone_mode() != clone_mode_t::cloning_prefab_instance)
            {
                return false;
            }
            // A clone keeps prefab ids only at and below an instance root inside it. A plain
            // branch that merely contains an instance is content of whatever container the
            // branch sits in; a copy of that part is the container's addition, not its content
            // twice over - and two entities under one id would leave the container matching
            // whichever it met last.
            auto current = obj;
            bool inside_instance = false;
            while(current)
            {
                if(current.all_of<prefab_component>())
                {
                    inside_instance = true;
                    break;
                }
                if(current == save_ctx.save_source)
                {
                    break;
                }
                const auto* trans_comp = current.try_get<transform_component>();
                current = trans_comp != nullptr ? entt::const_handle(trans_comp->get_parent()) : entt::const_handle{};
            }
            return inside_instance;
        } 
    }
    return true;
}

/**
 * @brief The serialization keys for one component type, derived once.
 *
 * entt::get_name looks the name up in a std::map<std::string, meta_any> keyed by
 * const char*, so each call built a temporary std::string for the lookup and returned a
 * copy - and both the save and load paths asked for it once per component type per
 * entity, then concatenated "has_" onto the result. With 32 serializable types that was
 * ~100 allocations per entity before any data moved.
 *
 * Held by reference-returning statics rather than computed inline: NameValuePair stores
 * name.c_str() as a bare pointer, so a stable string is also safer than the temporary
 * these call sites used to build.
 *
 * Initialised on first use, which is the first save or load - long after the REFLECT
 * blocks have run at static-init time, so the reflected name is available rather than
 * entt::get_name's mangled fallback.
 */
template<typename Component>
struct component_keys
{
    static auto get() -> const component_keys&
    {
        static const component_keys instance{};
        return instance;
    }

    std::string name;
    std::string has_name;
    /// The two names with their hashes, computed once: what an archive that compares hashes reads.
    ser20::literal_name name_key{nullptr, 0};
    ser20::literal_name has_name_key{nullptr, 0};

private:
    component_keys() : name(entt::get_name(entt::resolve<Component>())), has_name("has_" + name)
    {
        name_key = {name.c_str(), ser20::name_hash(name.data(), name.size())};
        has_name_key = {has_name.c_str(), ser20::name_hash(has_name.data(), has_name.size())};
    }
};

/**
 * @brief The serializable component types by the hash of their has_<component> key, so the components an
 *        entity's document states are read in one pass over its keys instead of asked for one type at a time.
 *
 * Most of the types are absent from any one entity, and asking an archive for an absent name searches the
 * object; the pass reads each key once.
 */
class stated_component_table
{
public:
    static constexpr size_t type_count = std::tuple_size_v<all_serializeable_components>;
    using type_set = std::bitset<type_count>;

    static auto get() -> const stated_component_table&
    {
        static const stated_component_table instance{};
        return instance;
    }

    /// The types whose has_<component> key the object at the archive's read position holds.
    template<typename Archive>
    auto read(const Archive& ar) const -> type_set
    {
        type_set stated;
        ar.forEachMemberKey(
            [&](uint64_t hash)
            {
                const auto index = index_.find(hash);
                if(index != serialization::name_index::none)
                {
                    stated.set(index);
                }
            });
        return stated;
    }

private:
    stated_component_table()
    {
        index_.reserve(type_count);
        hpp::for_each_tuple_type<all_serializeable_components>(
            [&](auto index)
            {
                using ctype = std::tuple_element_t<decltype(index)::value, all_serializeable_components>;
                index_.insert(component_keys<ctype>::get().has_name_key.hash, uint32_t(decltype(index)::value));
            });
    }

    /// Each type's index by the hash of its has_<component> key.
    serialization::name_index index_;
};

/// Whether the document being replayed removed a component it does not have: it states the
/// component as a whole. Asked only where the document lacks it.
inline auto is_stated_removed(const std::string& has_name) -> bool
{
    auto* path_ctx = serialization::get_path_context();
    if(path_ctx == nullptr)
    {
        return false;
    }
    serialization::path_segment_guard guard(has_name);
    return path_ctx->is_property_stated_whole(path_ctx->get_current_path());
}

/**
 * @brief Reports a statement that keeps a whole component of the document's own content the
 *        document no longer has.
 *
 * Such a statement removed the component when the asset had it. The asset lost it since, so
 * it states nothing - and if the asset gains the component again, it is a new one the
 * statement must not hide. The replay filter held the document's has_<component> back, so it
 * is read here, past the filter.
 */
template<typename Archive>
void note_if_statement_stale(Archive& ar, const std::string& has_name)
{
    auto* path_ctx = serialization::get_path_context();
    if(path_ctx == nullptr || !path_ctx->is_property_kept_whole_callback)
    {
        return;
    }
    serialization::path_segment_guard guard(has_name);
    if(!path_ctx->is_property_kept_whole(path_ctx->get_current_path()))
    {
        return;
    }
    bool document_has = false;
    try_serialize_direct(ar, ser20::make_nvp(has_name, document_has));
    if(!document_has)
    {
        path_ctx->note_stale_property(path_ctx->get_current_path());
    }
}

template<typename Component>
auto should_load_component(const entt::handle& obj) -> bool
{
    if constexpr(std::is_same_v<Component, id_component>)
    {
        // Instance entity UIDs are per-instance (implicit override). When syncing /
        // loading into an existing prefab hierarchy, never overwrite them from the
        // prefab asset. New entities still get a UID via generate_if_nil.
        auto& load_ctx = get_load_context();
        if(load_ctx.is_updating_prefab())
        {
            auto& id_comp = obj.get_or_emplace<id_component>();
            id_comp.generate_if_nil();
            return false;
        }
    }
    return true;
}

SAVE(entt::const_handle)
{
    save_entity(ar, obj, entity_flags::none);
}
SAVE_INSTANTIATE(entt::const_handle, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(entt::const_handle, ser20::oarchive_binary_t);

LOAD(entt::handle)
{

    load_entity(ar, obj, entity_flags::none);
}

LOAD_INSTANTIATE(entt::handle, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(entt::handle, ser20::iarchive_binary_t);

SAVE(const_entity_handle_link)
{
    // Saving entity links is a little more complex than just entities
    // The rule is as follows.
    // If we are saving as single entity hierarch :
    // If the entity link is not part of it :
    // -> if we are saving to prefab, break the link
    // -> if we are duplicating resolve the link on load with exsisting scene.
    entity_flags flags = entity_flags::resolve_with_loaded;
    entt::const_handle to_save = obj.handle;

    auto& save_ctx = get_save_context();

    bool is_saving_single = save_ctx.save_source.valid();
    if(is_saving_single)
    {
        // is the entity a child of the hierarchy that we are saving?
        bool save_source_is_parent = is_parent(save_ctx.save_source, obj.handle);

        // if it is an external entity
        if(!save_source_is_parent)
        {
            if(save_ctx.is_saving_to_prefab())
            {
                // when saving prefabs, external entities
                // should not be saved
                to_save = {};
            }
            else
            {
                // when saving entities for duplication purpose, external entities
                // should not be resolved from the existing scene
                flags = entity_flags::resolve_with_existing;
            }
        }
        else
        {
            if(!save_ctx.is_saving_to_prefab())
            {
                flags = entity_flags::resolve_with_existing;
            }
        }
    }

    try_save(ar, ser20::make_nvp("flags", flags));
    save_entity(ar, to_save, flags);
}
SAVE_INSTANTIATE(const_entity_handle_link, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(const_entity_handle_link, ser20::oarchive_binary_t);

LOAD(entity_handle_link)
{
    // A link is one value: once a path filter lets it through, every part of it is read.
    const serialization::path_context_pause whole_link;
    entity_flags flags{};
    try_load(ar, ser20::make_nvp("flags", flags));

    load_entity(ar, obj.handle, flags);
}

LOAD_INSTANTIATE(entity_handle_link, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(entity_handle_link, ser20::iarchive_binary_t);



SAVE(entity_components<entt::const_handle>)
{
    hpp::for_each_tuple_type<unravel::all_serializeable_components>(
        [&](auto index)
        {
            using ctype = std::tuple_element_t<decltype(index)::value, unravel::all_serializeable_components>;
           
            if(!should_save_component<ctype>(obj.entity))
            {
                return;
            }
           
            auto component = obj.entity.try_get<ctype>();
            if(!component)
            {
                return;
            }

            const auto& keys = component_keys<ctype>::get();

            try_save(ar, ser20::make_nvp(keys.has_name_key, true));
            try_save(ar, ser20::make_nvp(keys.name_key, *component));
        });
}
SAVE_INSTANTIATE(entity_components<entt::const_handle>, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(entity_components<entt::const_handle>, ser20::oarchive_binary_t);

LOAD(entity_components<entt::handle>)
{
    // The components the document states, from its keys in one pass: a type it does not state is not asked for.
    stated_component_table::type_set stated;
    if constexpr(can_list_member_keys<Archive>)
    {
        stated = stated_component_table::get().read(ar);
    }
    else
    {
        stated.set();
    }

    hpp::for_each_tuple_type<unravel::all_serializeable_components>(
        [&](auto index)
        {
            using ctype = std::tuple_element_t<decltype(index)::value, unravel::all_serializeable_components>;

            if(!should_load_component<ctype>(obj.entity))
            {
                return;
            }

            const auto& keys = component_keys<ctype>::get();

            bool has_component = false;
            if(stated.test(decltype(index)::value))
            {
                serialize_check(keys.has_name,
                                [&]() -> bool
                                {
                                    return try_serialize_direct(ar,
                                                                ser20::make_nvp(keys.has_name_key, has_component));
                                });
            }

            if(has_component)
            {
                auto& component = obj.entity.get_or_emplace<ctype>();

                serialize_check(keys.name,
                                [&]() -> bool
                                {
                                    return try_serialize_direct(ar, ser20::make_nvp(keys.name_key, component));
                                });

                emit_on_load<ctype>(*obj.entity.registry(), obj.entity.entity());

            }
            else if(obj.entity.all_of<ctype>() && is_stated_removed(keys.has_name))
            {
                obj.entity.remove<ctype>();
            }
            else
            {
                note_if_statement_stale(ar, keys.has_name);
            }
            
            if constexpr(std::is_same_v<ctype, id_component>)
            {
                auto& comp = obj.entity.get_or_emplace<ctype>();
                comp.generate_if_nil();
            }
            if constexpr(std::is_same_v<ctype, tag_component>)
            {
                auto& comp = obj.entity.get_or_emplace<ctype>();
                (void)comp;
            }
            if constexpr(std::is_same_v<ctype, layer_component>)
            {
                auto& comp = obj.entity.get_or_emplace<ctype>();
                (void)comp;
            }
            

    
        });


    // if we are cloning
    // we need to generate a new id for the entity
    auto& load_ctx = get_load_context();
    if(load_ctx.is_cloning())
    {
        if(load_ctx.get_clone_mode() != clone_mode_t::cloning_prefab_instance)
        {
            // and are not the root of the prefab,
            obj.entity.remove<prefab_id_component>();
        }

        auto id_comp = obj.entity.try_get<id_component>();
        if(id_comp)
        {
            id_comp->regenerate_id();
        }

    }
}
LOAD_INSTANTIATE(entity_components<entt::handle>, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(entity_components<entt::handle>, ser20::iarchive_binary_t);

SAVE(entity_data<entt::const_handle>)
{
    SAVE_FUNCTION_NAME(ar, obj.components.entity);
    try_save(ar, ser20::make_nvp("components", obj.components));
}
SAVE_INSTANTIATE(entity_data<entt::const_handle>, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(entity_data<entt::const_handle>, ser20::oarchive_binary_t);

LOAD(entity_data<entt::handle>)
{
    entt::handle e;
    {
        // Marks this resolution as a record rather than a link; see
        // load_context::resolving_record.
        auto& load_ctx = get_load_context();
        load_ctx.resolving_record = true;
        load_ctx.pending_nested_owner = {};
        load_ctx.pending_record_is_own_content = false;
        LOAD_FUNCTION_NAME(ar, e);
        load_ctx.resolving_record = false;
    }

    if(e)
    {
        auto& load_ctx = get_load_context();
        const auto owner = load_ctx.pending_nested_owner;
        load_ctx.pending_nested_owner = {};
        load_ctx.current_nested_owner = owner;
        load_ctx.current_record_is_own_content = load_ctx.pending_record_is_own_content;
        load_ctx.pending_record_is_own_content = false;

        bool pushed = push_entity_path(e);
        obj.components.entity = e;
        try_load(ar, ser20::make_nvp("components", obj.components));
        pop_entity_path(pushed);

        load_ctx.current_nested_owner = {};
        load_ctx.current_record_is_own_content = false;

    }
}
LOAD_INSTANTIATE(entity_data<entt::handle>, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(entity_data<entt::handle>, ser20::iarchive_binary_t);

} // namespace ser20

namespace unravel
{
namespace
{

void flatten_hierarchy(entt::const_handle obj, std::vector<entity_data<entt::const_handle>>& entities)
{
    auto& trans_comp = obj.get<transform_component>();
    const auto& children = trans_comp.get_children();

    entity_data<entt::const_handle> data;
    data.components.entity = obj;

    entities.emplace_back(data);

    entities.reserve(entities.size() + children.size());
    for(const auto& child : children)
    {
        flatten_hierarchy(child, entities);
    }
}

/// The key of a copy's record list: see load_context::record_list.
constexpr const char* RECORD_LIST_KEY = "records";

/// The entities a copy of one hierarchy holds records for, named as its records name them, written before the
/// records so a reader knows them before any reference to them.
template<typename Archive>
void write_record_list(Archive& ar, const std::vector<entity_data<entt::const_handle>>& entities)
{
    if(get_save_context().writes_entity_ids())
    {
        std::vector<entt::entity> ids;
        ids.reserve(entities.size());
        for(const auto& data : entities)
        {
            ids.push_back(data.components.entity.entity());
        }
        try_save(ar, ser20::make_nvp(RECORD_LIST_KEY, ids));
        return;
    }
    std::vector<hpp::uuid> uids;
    uids.reserve(entities.size());
    for(const auto& data : entities)
    {
        // The id its record writes: save_entity_uuid gives one to an entity without.
        auto& id_comp = const_handle_cast(data.components.entity).get_or_emplace<id_component>();
        id_comp.generate_if_nil();
        uids.push_back(id_comp.id);
    }
    try_save(ar, ser20::make_nvp(RECORD_LIST_KEY, uids));
}

/// Whether a single-root save writes a record list: a copy - a clone, an undo snapshot, the clipboard - and not a
/// prefab file, whose references out of the file are dropped when it is written.
inline auto lists_records(bool is_single_root) -> bool
{
    return is_single_root && !get_save_context().is_saving_to_prefab();
}

/// One root's entities, and what its document states about the content it nests: the content of a
/// prefab file, of one element of a scene's "roots", and of a copy of one hierarchy.
template<typename Archive>
void save_root_content(Archive& ar, entt::const_handle obj, bool is_single_root)
{
    bool pushed = push_save_context();
    if(get_save_context().registry == nullptr)
    {
        get_save_context().registry = obj.registry();
    }

    bool is_root = obj.all_of<root_component>();
    if(!is_root)
    {
        const_handle_cast(obj).emplace<root_component>();
    }

    auto& trans_comp = obj.get<transform_component>();

    std::vector<entity_data<entt::const_handle>> entities;
    flatten_hierarchy(obj, entities);

    // A prefab document's own statements - what it says about the content it nests - written
    // before the records, so they are known before any record that depends on them loads.
    if(get_save_context().is_saving_to_prefab())
    {
        const auto statements = fold_document_statements(const_handle_cast(obj));
        try_save(ar, ser20::make_nvp("statements", statements));
    }

    if(lists_records(is_single_root))
    {
        write_record_list(ar, entities);
    }

    try_save(ar, ser20::make_nvp("entities", entities));

    // Written only when the deploy bake has already resolved nested instances, so an
    // ordinary save never claims it. Absent means "not resolved", which is the safe
    // reading for every document written before this existed.
    if(get_save_context().nesting_resolved)
    {
        try_save(ar, ser20::make_nvp("nesting_resolved", true));
    }

    if(!is_root)
    {
        const_handle_cast(obj).erase<root_component>();
    }

    pop_save_context(pushed);
}

/// A single-root document: a prefab file, and the clipboard, clone and undo copies of a subtree.
template<typename Archive>
void save_to_archive(Archive& ar, entt::const_handle obj)
{
    // First, where a reader that looks only at the head of the file finds it.
    const uint32_t version = PREFAB_DOCUMENT_VERSION;
    try_save(ar, ser20::make_nvp("version", version));
    save_root_content(ar, obj, true);
}

/// The document's statements, before its records: the filter asks "does this document state it" while they load.
/// Only a prefab document carries them; a scene reads one root at a time and must not pay the absent-key probe for
/// each (~2us per probe).
template<typename Archive>
void read_document_statements(Archive& ar)
{
    auto& load_ctx = get_load_context();
    if(load_ctx.document_uid.is_nil())
    {
        return;
    }
    prefab_statements statements;
    if(try_load(ar, ser20::make_nvp("statements", statements)))
    {
        load_ctx.document_statements = std::move(statements);
        load_ctx.has_document_statements = true;
    }
}

/// One root's entities, in the order they were written.
template<typename Archive>
auto read_root_entities(Archive& ar) -> std::vector<entity_data<entt::handle>>
{
    std::vector<entity_data<entt::handle>> entities;
    try_load(ar, ser20::make_nvp("entities", entities));
    return entities;
}

/// The deploy bake's marker that the nested instances are already resolved.
template<typename Archive>
void read_nesting_resolved(Archive& ar)
{
    bool nesting_resolved = false;
    if(try_load(ar, ser20::make_nvp("nesting_resolved", nesting_resolved)) && nesting_resolved)
    {
        get_load_context().nesting_resolved = true;
    }
}

/// Hands one root's loaded entities to the load context, and returns the root.
auto adopt_root_entities(std::vector<entity_data<entt::handle>> entities) -> entt::handle
{
    entt::handle result{};
    if(!entities.empty())
    {
        result = entities.front().components.entity;
    }
    auto& load_ctx = get_load_context();
    load_ctx.entities.reserve(load_ctx.entities.size() + entities.size());
    std::move(entities.begin(), entities.end(), std::back_inserter(load_ctx.entities));
    return result;
}

/// A copy's record list, named as the copy names its entities; not set when the document has none.
template<typename Archive>
auto read_record_list_entries(Archive& ar) -> load_context::record_list
{
    load_context::record_list records;
    if(get_load_context().reads_entity_ids())
    {
        std::vector<entt::entity> ids;
        records.is_set = try_load(ar, ser20::make_nvp(RECORD_LIST_KEY, ids));
        records.ids.insert(ids.begin(), ids.end());
        return records;
    }
    std::vector<hpp::uuid> uids;
    records.is_set = try_load(ar, ser20::make_nvp(RECORD_LIST_KEY, uids));
    records.uids.insert(uids.begin(), uids.end());
    return records;
}

/// A copy's record list, before its records. Only a single-root document that is not a prefab carries one, so
/// prefab and scene loads do not pay the absent-key probe.
template<typename Archive>
auto read_record_list(Archive& ar, bool is_single_root) -> load_context::record_list
{
    if(!is_single_root || !get_load_context().document_uid.is_nil())
    {
        return {};
    }
    return read_record_list_entries(ar);
}

/// Reads one root's content: a single-root document, or one element of a scene's "roots".
template<typename Archive>
auto load_from_archive_impl(Archive& ar, entt::registry& registry, bool is_single_root) -> entt::handle
{
    read_document_statements(ar);
    auto& load_ctx = get_load_context();
    // The list is this document's alone: a document read inside it (a nested load sharing the context) reads its own.
    auto outer_records = std::exchange(load_ctx.records, read_record_list(ar, is_single_root));
    auto entities = read_root_entities(ar);
    get_load_context().records = std::move(outer_records);
    read_nesting_resolved(ar);
    return adopt_root_entities(std::move(entities));
}

/// The string the first layout wrote as each root's "version".
constexpr const char* FIRST_LAYOUT_VERSION_TEXT = "1.0.0";

/// Reads one root of a scene in the first layout. Every root's members sit side by side in one object, told apart
/// only by reading them in file order, so the root's own "version" string is read too, to step past it.
template<typename Archive>
auto load_first_layout_root(Archive& ar) -> entt::handle
{
    auto entities = read_root_entities(ar);
    std::string root_version;
    try_load(ar, ser20::make_nvp("version", root_version));
    read_nesting_resolved(ar);
    return adopt_root_entities(std::move(entities));
}

/// A member name no document holds. The JSON archive answers every name as present at a level that is not an object
/// with members, so asking for this one tells such a level apart wherever the read position is.
constexpr const char* NO_MEMBER_NAME = "";

/// Whether a document's top level is an object with members, which every scene and prefab document is.
template<typename Archive>
auto has_members(const Archive& ar) -> bool
{
    if constexpr(can_list_member_keys<Archive>)
    {
        bool has_member = false;
        ar.forEachMemberKey(
            [&](uint64_t)
            {
                has_member = true;
            });
        return has_member;
    }
    else
    {
        return !ar.hasNextName(NO_MEMBER_NAME);
    }
}

/// Whether a document is a scene file, which holds many roots, rather than a single-root document.
template<typename Archive>
auto is_scene_document(const Archive& ar) -> bool
{
    if constexpr(can_probe_names<Archive>)
    {
        return has_members(ar) && (ar.hasNextName("roots") || ar.hasNextName("entities_count"));
    }
    else
    {
        return false;
    }
}

/// The name a message gives a document of the given kind: "scene" or "prefab".
auto get_document_kind_name(document_kind kind) -> hpp::string_view
{
    return kind == document_kind::scene ? hpp::string_view("scene") : hpp::string_view("prefab");
}

/// The newest layout this build reads for documents of the given kind.
auto get_newest_document_version(document_kind kind) -> uint32_t
{
    return kind == document_kind::scene ? SCENE_DOCUMENT_VERSION : PREFAB_DOCUMENT_VERSION;
}

/// What a message calls a document after its kind: its asset key, or "file" when it has none.
auto get_document_name(hpp::string_view key) -> hpp::string_view
{
    return key.empty() ? hpp::string_view("file") : key;
}

/// Why this build does not read a document of the given kind in the given layout, or an empty string when it does.
auto describe_unreadable_version(document_kind kind, uint32_t version, hpp::string_view key) -> std::string
{
    const auto newest = get_newest_document_version(kind);
    if(version >= FIRST_DOCUMENT_VERSION && version <= newest)
    {
        return {};
    }
    const auto kind_name = get_document_kind_name(kind);
    const auto engine = version::get_current().to_string();
    if(version == UNKNOWN_DOCUMENT_VERSION)
    {
        return fmt::format("The {} {} does not name a {} version this engine ({}) knows, so the engine did not load "
                           "it. A {} names its version as a whole number, and this engine reads {} {}.",
                           kind_name,
                           get_document_name(key),
                           kind_name,
                           engine,
                           kind_name,
                           kind_name,
                           describe_readable_versions(newest));
    }
    return fmt::format("The {} {} is in {} version {}, which a newer engine wrote. This engine ({}) reads {} {}, so it "
                       "did not load the {}. Open it with the engine that saved it, or update this engine.",
                       kind_name,
                       get_document_name(key),
                       kind_name,
                       version,
                       engine,
                       kind_name,
                       describe_readable_versions(newest),
                       kind_name);
}

/// Why a document was not loaded as the given kind: it is a document of the other kind.
auto describe_wrong_document_kind(document_kind expected, hpp::string_view key) -> std::string
{
    const auto file = key.empty() ? std::string("This file") : fmt::format("The file {}", key);
    if(expected == document_kind::prefab)
    {
        return fmt::format("{} is a scene, not a prefab, so it was not loaded as one: the prefab reader would load "
                           "only part of it. Scenes are opened with the scene reader.",
                           file);
    }
    return fmt::format("{} is not a scene: it holds neither a roots array nor a root count, so it was not loaded as "
                       "one.",
                       file);
}

/// Why a document that could not be parsed was not loaded.
auto describe_broken_document(document_kind kind, hpp::string_view key, hpp::string_view reason) -> std::string
{
    return fmt::format("The {} {} could not be read, so it was not loaded. The reader said: {}",
                       get_document_kind_name(kind),
                       get_document_name(key),
                       reason);
}

/// Why a document with no content was not loaded.
auto describe_empty_document(document_kind kind, hpp::string_view key) -> std::string
{
    return fmt::format("The {} {} has no content: its file is empty or could not be read, so it was not loaded.",
                       get_document_kind_name(kind),
                       get_document_name(key));
}

/// Refuses a scene file handed to the single-root reader, which would read part of it or none of it.
template<typename Archive>
auto refuses_scene_document(const Archive& ar) -> bool
{
    if(!is_scene_document(ar))
    {
        return false;
    }
    APPLOG_ERROR("{}", describe_wrong_document_kind(document_kind::prefab, {}));
    return true;
}

/// Reads a single-root document over @p e. False, with @p e as it was, for a scene file.
template<typename Archive>
auto load_from_archive_start(Archive& ar, entt::registry& registry, entt::handle& e) -> bool
{
    if(refuses_scene_document(ar))
    {
        return false;
    }
    bool pushed = push_load_context(registry);
    e = load_from_archive_impl(ar, registry, true);
    pop_load_context(pushed);
    return true;
}

template<typename Archive>
auto load_from_archive_start(Archive& ar, entt::registry& registry) -> entt::handle
{
    if(refuses_scene_document(ar))
    {
        return {};
    }
    bool pushed = push_load_context(registry);

    auto obj = load_from_archive_impl(ar, registry, true);

    pop_load_context(pushed);

    return obj;
}

template<typename Archive>
void load_from_archive(Archive& ar, entt::handle& obj)
{
    obj = load_from_archive_start(ar, *obj.registry());
}

/// One root of a scene file: the root's content, as a prefab file holds it without its version.
template<typename Handle>
struct scene_root_record
{
    Handle root{};
};

/// One root of a copy of several hierarchies: its entities. The copy's record list covers every root, so it is
/// written once for the whole document (save_clone_to_stream).
template<typename Handle>
struct clone_root_record
{
    Handle root{};
};

} // namespace
} // namespace unravel

namespace ser20
{
SAVE(unravel::scene_root_record<entt::const_handle>)
{
    unravel::save_root_content(ar, obj.root, false);
}

LOAD(unravel::scene_root_record<entt::handle>)
{
    obj.root = unravel::load_from_archive_impl(ar, *unravel::get_load_context().reg, false);
}

SAVE(unravel::clone_root_record<entt::const_handle>)
{
    // The hierarchy being written: what tells a link inside the copy from one out of it, and where the prefab
    // ids a clone keeps stop.
    auto& save_ctx = unravel::get_save_context();
    const auto outer_source = std::exchange(save_ctx.save_source, obj.root);
    unravel::save_root_content(ar, obj.root, false);
    save_ctx.save_source = outer_source;
}

LOAD(unravel::clone_root_record<entt::handle>)
{
    obj.root = unravel::adopt_root_entities(unravel::read_root_entities(ar));
}
} // namespace ser20

namespace unravel
{
namespace
{

/// The roots of a registry in hierarchy order, which root_component::order keeps. The storage is
/// iterated from its last element and only the hierarchy panel sorts it, so writing in storage
/// order would reverse the roots in every save made without that sort.
auto collect_roots_in_order(const entt::registry& reg) -> std::vector<scene_root_record<entt::const_handle>>
{
    std::vector<std::pair<uint64_t, entt::entity>> ordered;
    reg.view<root_component, transform_component>().each(
        [&](entt::entity e, const root_component& root, const transform_component&)
        {
            ordered.emplace_back(root.order, e);
        });
    std::sort(ordered.begin(), ordered.end());
    std::vector<scene_root_record<entt::const_handle>> roots;
    roots.reserve(ordered.size());
    std::transform(ordered.begin(),
                   ordered.end(),
                   std::back_inserter(roots),
                   [&](const auto& item)
                   {
                       return scene_root_record<entt::const_handle>{entt::const_handle(reg, item.second)};
                   });
    return roots;
}

template<typename Archive>
void save_to_archive(Archive& ar, const entt::registry& reg)
{
    bool pushed = push_save_context();
    if(get_save_context().registry == nullptr)
    {
        get_save_context().registry = &reg;
    }

    // First, where a reader that looks only at the head of the file finds it.
    const uint32_t version = SCENE_DOCUMENT_VERSION;
    try_save(ar, ser20::make_nvp("version", version));

    if(get_save_context().nesting_resolved)
    {
        try_save(ar, ser20::make_nvp("nesting_resolved", true));
    }

    const auto roots = collect_roots_in_order(reg);
    try_save(ar, ser20::make_nvp("roots", roots));

    pop_save_context(pushed);
}

/// The scene layout that holds its roots in a "roots" array.
constexpr uint32_t ROOTS_SCENE_DOCUMENT_VERSION = 2;

/// The layout a document names in its "version" member: a whole number, or the string the first layout wrote.
/// Reads the member.
template<typename Archive>
auto read_version_member(Archive& ar) -> uint32_t
{
    uint64_t number = 0;
    if(try_load(ar, ser20::make_nvp("version", number)))
    {
        return number <= std::numeric_limits<uint32_t>::max() ? static_cast<uint32_t>(number)
                                                               : UNKNOWN_DOCUMENT_VERSION;
    }
    std::string text;
    const bool is_first_layout = try_load(ar, ser20::make_nvp("version", text)) && text == FIRST_LAYOUT_VERSION_TEXT;
    return is_first_layout ? FIRST_DOCUMENT_VERSION : UNKNOWN_DOCUMENT_VERSION;
}

/**
 * @brief The layout of a parsed scene or prefab document, before any of its content is read.
 *
 * What every loader decides by, and read_document_version too, so a file a check calls readable is one the
 * loaders read. Reads the "version" member when the layout is told by it; members are found by name, so a reader
 * of the content after it is not disturbed.
 */
template<typename Archive>
auto read_archive_version(Archive& ar) -> uint32_t
{
    if(!has_members(ar))
    {
        return UNKNOWN_DOCUMENT_VERSION;
    }
    // Asked first: the first layout names no version of its own, and its roots' "version" strings sit beside it.
    if(ar.hasNextName("entities_count"))
    {
        return FIRST_DOCUMENT_VERSION;
    }
    if(ar.hasNextName("version"))
    {
        return read_version_member(ar);
    }
    if(ar.hasNextName("roots"))
    {
        return ROOTS_SCENE_DOCUMENT_VERSION;
    }
    return ar.hasNextName("entities") ? FIRST_DOCUMENT_VERSION : UNKNOWN_DOCUMENT_VERSION;
}

/// What a document says of itself, and why this build does not load it, if it does not.
struct document_check
{
    uint32_t version{UNKNOWN_DOCUMENT_VERSION};
    std::string problem;
};

/// Reads the layout of a document to be loaded as a scene, and why this build does not load it, if it does not.
template<typename Archive>
auto check_scene_document(Archive& ar, hpp::string_view key) -> document_check
{
    document_check check;
    const bool is_scene = is_scene_document(ar);
    check.version = read_archive_version(ar);
    check.problem = describe_unreadable_version(document_kind::scene, check.version, key);
    if(check.problem.empty() && !is_scene)
    {
        check.problem = describe_wrong_document_kind(document_kind::scene, key);
    }
    return check;
}

/// Reads the layout of a document to be loaded as a prefab, and why this build does not load it, if it does not.
template<typename Archive>
auto check_prefab_document(Archive& ar, hpp::string_view key) -> document_check
{
    document_check check;
    // Told first: a scene's version names a scene layout, which says nothing about prefabs.
    const bool is_scene = is_scene_document(ar);
    check.version = read_archive_version(ar);
    check.problem = is_scene ? describe_wrong_document_kind(document_kind::prefab, key)
                             : describe_unreadable_version(document_kind::prefab, check.version, key);
    return check;
}

/// The roots of a scene file in the first layout: a root count, then one "entities" key per root
/// in the same object, told apart only by reading the keys in file order.
template<typename Archive>
auto read_first_layout_roots(Archive& ar, size_t count) -> std::vector<entt::handle>
{
    std::vector<entt::handle> roots;
    roots.reserve(count);
    for(size_t i = 0; i < count; ++i)
    {
        // load_first_layout_root creates the entities it needs and returns the root, so no
        // scratch entity is handed in: it would be abandoned, one componentless entity per root.
        roots.push_back(load_first_layout_root(ar));
    }
    return roots;
}

template<typename Archive>
auto read_roots(Archive& ar) -> std::vector<entt::handle>
{
    std::vector<scene_root_record<entt::handle>> records;
    try_load(ar, ser20::make_nvp("roots", records));
    std::vector<entt::handle> roots;
    roots.reserve(records.size());
    std::transform(records.begin(),
                   records.end(),
                   std::back_inserter(roots),
                   [](const auto& record)
                   {
                       return record.root;
                   });
    return roots;
}

/// Reads the roots of a scene document whose layout is known into a registry, next to what is in it.
template<typename Archive>
void read_scene_document(Archive& ar, entt::registry& reg, uint32_t version)
{
    // The first layout's count is read before anything else, at the head of the file.
    size_t count = 0;
    if(version == FIRST_DOCUMENT_VERSION)
    {
        try_load(ar, ser20::make_nvp("entities_count", count));
    }
    bool pushed = push_load_context(reg);
    read_nesting_resolved(ar);
    std::vector<entt::handle> roots;
    {
        APP_SCOPE_PERF("Scene/Load/Read Entities");
        roots = version == FIRST_DOCUMENT_VERSION ? read_first_layout_roots(ar, count) : read_roots(ar);
    }
    // A scene from before ids named their document: attributed here, before any instance in
    // it syncs, so the instances' own assets can tell their content from what was added.
    if(get_load_context().saw_unqualified_ids)
    {
        for(auto& root : roots)
        {
            qualify_legacy_prefab_ids(root, {}, true);
        }
    }
    if(!get_load_context().legacy_overrides.empty())
    {
        convert_legacy_override_state(reg, {}, {});
    }
    for(auto& root : roots)
    {
        convert_positional_script_overrides_under(root);
    }
    pop_load_context(pushed);
}

/**
 * @brief Reads a scene document into a registry, next to what is in it.
 *
 * @p clear runs once the document is known to be readable and before any of it loads: what a load replaces goes
 * only then, and a refused document leaves it as it was.
 * @return False, with the reason logged, when the document is refused.
 */
template<typename Archive>
auto load_from_archive(Archive& ar,
                       entt::registry& reg,
                       hpp::string_view key,
                       const std::function<void()>& clear = {}) -> bool
{
    const auto check = check_scene_document(ar, key);
    if(!check.problem.empty())
    {
        APPLOG_ERROR("{}", check.problem);
        return false;
    }
    if(clear)
    {
        clear();
    }
    read_scene_document(ar, reg, check.version);
    return true;
}

} // namespace

void save_to_stream(std::ostream& stream, entt::const_handle obj)
{
    if(stream.good())
    {
        // APPLOG_INFO_PERF(std::chrono::microseconds);

        // This subtree is becoming a prefab file, so everything nested inside it is that
        // file's content now - including whatever the user added or cloned in since it was
        // last written. Marking is otherwise derived on load, where it can only be inferred
        // from prefab uids that duplicates and clones share; here it is a fact.
        //
        // The const is an artifact of the parameter type. The registry behind a live handle
        // is not const - callers pass entities they are actively editing.
        const bool to_prefab = save_ctx_ptr != nullptr && save_ctx_ptr->is_saving_to_prefab();
        if(to_prefab && obj && obj.registry() != nullptr)
        {
            entt::handle mutable_obj{const_cast<entt::registry&>(*obj.registry()), obj.entity()};
            prepare_prefab_identity(mutable_obj, {}, true, {});
        }

        try
        {
            serialization::write_document(stream, [&](auto& ar) { save_to_archive(ar, obj); });
        }
        catch(const std::exception& e)
        {
            APPLOG_ERROR("Failed to save entity to stream: {}", e.what());
        }
    }
}

void save_to_file(const std::string& absolute_path, entt::const_handle obj)
{
    {
        std::ofstream stream(absolute_path);

        bool pushed = push_save_context();
        auto& save_ctx = get_save_context();
        save_ctx.save_source = obj;
        save_ctx.to_prefab = true;

        save_to_stream(stream, obj);

        save_ctx.to_prefab = false;
        save_ctx.save_source = {};
        pop_save_context(pushed);
    }
}

namespace asset_writer
{
auto atomic_save_to_file(const fs::path& key, entt::const_handle obj) -> bool
{
    bool saved = false;
    const bool pushed = push_save_context();
    auto& save_ctx = get_save_context();
    const auto previous_document = save_ctx.document_uid;
    try
    {
        fs::path absolute_key = fs::absolute(fs::resolve_protocol(key));

        // The file being written, so the ids this save issues can name it. Registered here if
        // it is new - the watcher would do the same a moment later - so the uid is the one
        // every later load of this file sees.
        auto& am = engine::context().get_cached<asset_manager>();
        save_ctx.document_uid = am.add_asset_for_path(absolute_key);

        fs::error_code err;
        atomic_write_file(
            absolute_key,
            [&](const fs::path& temp)
            {
                save_to_file(temp.string(), obj);
            },
            err);
        saved = !err;
    }
    catch(const std::exception& e)
    {
        APPLOG_ERROR("Failed to save object to file: {0}", e.what());
    }
    save_ctx.document_uid = previous_document;
    pop_save_context(pushed);
    return saved;
}

auto atomic_save_to_file(const fs::path& key, entt::handle obj) -> bool
{
    return atomic_save_to_file(key, entt::const_handle{obj});
}
} // namespace asset_writer

void load_from_view(hpp::string_view view, entt::registry& obj)
{
    if(!view.empty())
    {
        // APPLOG_INFO_PERF(std::chrono::microseconds);

        try
        {
            serialization::read_document(view, [&](auto& ar) { load_from_archive_start(ar, obj); });
        }
        catch(const std::exception& e)
        {
            APPLOG_ERROR("Failed to load entity from view: {}", e.what());
        }
    }
}

void load_from_stream(std::istream& stream, entt::registry& obj)
{
    if(stream.good())
    {
        // APPLOG_INFO_PERF(std::chrono::microseconds);
        try
        {
            serialization::read_document(stream, [&](auto& ar) { load_from_archive_start(ar, obj); });
        }
        catch(const std::exception& e)
        {
            APPLOG_ERROR("Failed to load entity from stream: {}", e.what());
        }
    }
}

void load_from_view(hpp::string_view view, entt::handle& obj)
{
    if(!view.empty())
    {
        // APPLOG_INFO_PERF(std::chrono::microseconds);

        try
        {
            serialization::read_document(view, [&](auto& ar) { load_from_archive(ar, obj); });
        }
        catch(const std::exception& e)
        {
            APPLOG_ERROR("Failed to load entity from view: {}", e.what());
        }
    }
}

void load_from_stream(std::istream& stream, entt::handle& obj)
{
    if(stream.good())
    {
        // APPLOG_INFO_PERF(std::chrono::microseconds);
        try
        {
            serialization::read_document(stream, [&](auto& ar) { load_from_archive(ar, obj); });
        }
        catch(const std::exception& e)
        {
            APPLOG_ERROR("Failed to load entity from stream: {}", e.what());
        }
    }
}

void load_from_file(const std::string& absolute_path, entt::handle& obj)
{
    fs::file_istream input(absolute_path);
    if(!input.is_open())
    {
        return;
    }
    load_from_stream(input, obj);
}

namespace
{

/// Assets currently being expanded, innermost last. Prefab A may contain an instance of B
/// which contains an instance of A; without this the expansion never terminates.
thread_local std::vector<hpp::uuid> expanding_prefabs;

/// Backstop for anything the cycle check cannot see - a chain long enough to be a mistake.
constexpr size_t max_prefab_nesting_depth = 16;

struct scoped_prefab_expansion
{
    explicit scoped_prefab_expansion(const hpp::uuid& uid)
    {
        if(uid.is_nil())
        {
            return;
        }

        if(expanding_prefabs.size() >= max_prefab_nesting_depth)
        {
            APPLOG_ERROR("Prefab nesting deeper than {} levels. Refusing to expand further.",
                         max_prefab_nesting_depth);
            return;
        }

        if(std::find(expanding_prefabs.begin(), expanding_prefabs.end(), uid) != expanding_prefabs.end())
        {
            APPLOG_ERROR("Prefab {} contains itself, directly or through another prefab. "
                         "Refusing to expand it again.",
                         hpp::to_string(uid));
            return;
        }

        expanding_prefabs.push_back(uid);
        entered_ = true;
    }

    ~scoped_prefab_expansion()
    {
        if(entered_)
        {
            expanding_prefabs.pop_back();
        }
    }

    scoped_prefab_expansion(const scoped_prefab_expansion&) = delete;
    auto operator=(const scoped_prefab_expansion&) -> scoped_prefab_expansion& = delete;

    /// False when the expansion was refused, in which case the caller must not proceed.
    auto entered() const -> bool
    {
        return entered_;
    }

private:
    bool entered_{};
};

void collect_nested_instance_roots(entt::handle obj, std::vector<entt::handle>& out, bool is_subtree_root)
{
    if(!obj)
    {
        return;
    }

    if(!is_subtree_root && obj.all_of<prefab_component>())
    {
        // Its own sync walks what is nested inside it, so stop here.
        out.push_back(obj);
        return;
    }

    if(auto* trans_comp = obj.try_get<transform_component>())
    {
        for(auto child : trans_comp->get_children())
        {
            collect_nested_instance_roots(child, out, false);
        }
    }
}

/**
 * @brief Settles the slots of the instances nested in a clone.
 *
 * A slot is kept when the document that placed it is an instance *inside* the clone - the
 * clone root or something below it. The copy is as much an instance of that document as the
 * original, and the document names the same slot in both, for the same reason two fresh
 * instantiates agree on their slots. A regenerated id would be a named slot the document does
 * not mention, which the clone's next sync would rebuild or remove.
 *
 * A slot placed by a document the clone is merely *inside of* goes nil: the copy is an
 * addition to that document, not its slot, and a named, unmentioned copy is what that
 * document's next sync would read as a dropped slot and remove. One rule, at any depth - an
 * instance the outer document added two levels down is told from the asset's own content by
 * whose name its slot carries, not by where it sits.
 */
void reconcile_cloned_slots(entt::handle obj, std::vector<hpp::uuid> instance_chain)
{
    auto* trans_comp = obj.try_get<transform_component>();
    if(trans_comp == nullptr)
    {
        return;
    }

    for(auto child : trans_comp->get_children())
    {
        auto* nested_prefab = child.try_get<prefab_component>();
        if(nested_prefab == nullptr)
        {
            reconcile_cloned_slots(child, instance_chain);
            continue;
        }

        const bool placed_inside_clone =
            !nested_prefab->instance_document.is_nil() &&
            std::find(instance_chain.begin(), instance_chain.end(), nested_prefab->instance_document) !=
                instance_chain.end();
        if(!placed_inside_clone)
        {
            nested_prefab->instance_id = {};
            nested_prefab->instance_document = {};
        }

        auto chain = instance_chain;
        chain.push_back(nested_prefab->source.uid());
        reconcile_cloned_slots(child, std::move(chain));
    }
}

} // namespace


/**
 * @brief Whether a document's "nesting already resolved" claim can be believed.
 *
 * Only in a deployed build, and the reason is about *who wrote the claim*, not about the
 * claim itself. The marker records that a bake resolved this asset's nested instances as of
 * when the bake ran, and nothing in the asset invalidates it afterwards. Believing it
 * unconditionally means serving stale content the moment an inner prefab is edited - which
 * is what happened, first in edit mode and then in a deployed build.
 *
 * What makes it safe here is that deploying is the only way to produce a deployed build,
 * and only the deploy writes marked documents at all: the cook stages them and overlays the
 * deploy destination, never the project's compiled cache. So
 * a marker seen at runtime was written by the deploy that produced the build being run,
 * describing that build. The freshness comes from the pipeline's ordering, the same way any
 * build system guarantees it - not from anything the document knows.
 *
 * Outside a deployed build, assets change under a marker that was written earlier, so it is ignored
 * and nested instances are refreshed on load. That costs an asset load per instance and is
 * always right.
 *
 * If baking ever becomes optional, or anything other than a deploy can write the marker,
 * this stops being true.
 */
auto can_trust_resolved_marker() -> bool
{
    auto* ctx = engine::try_context();
    return ctx != nullptr && ctx->has<deploy>();
}

namespace
{

/// Set while a resync is in progress, between the load and the point where each nested
/// instance has its local overrides back. Not on the load context: the load pushes and pops
/// its own, and this has to outlive that.
thread_local bool defer_nested_sync_flag{};

auto is_nested_sync_deferred() -> bool
{
    return defer_nested_sync_flag;
}
} // namespace

scoped_deferred_nested_sync::scoped_deferred_nested_sync() : previous_(defer_nested_sync_flag)
{
    defer_nested_sync_flag = true;
}

scoped_deferred_nested_sync::~scoped_deferred_nested_sync()
{
    defer_nested_sync_flag = previous_;
}

namespace
{

/**
 * @brief Whether a serialization path addresses a nested instance's own prefab bookkeeping.
 *
 * "entities/<uuid>/components/prefab_component/..." and the instance marker. Those describe
 * the link itself rather than the entity's contents, so the document that owns the instance
 * states them outright.
 */
struct serialization_path_parts
{
    hpp::uuid entity_uuid;

    /// Everything after "components/", so "tag_component/name" or "has_tag_component".
    hpp::string_view component_path;
    bool valid{};
};

/// Splits "entities/<uuid>/components/<component path>", the form path_context builds while
/// an entity's components are read.
auto split_serialization_path(const std::string& serialization_path) -> serialization_path_parts
{
    serialization_path_parts parts;

    const hpp::string_view path(serialization_path);
    const auto first = path.find('/');
    if(first == hpp::string_view::npos)
    {
        return parts;
    }
    const auto second = path.find('/', first + 1);
    if(second == hpp::string_view::npos)
    {
        return parts;
    }
    const auto third = path.find('/', second + 1);
    if(third == hpp::string_view::npos || third + 1 >= path.size())
    {
        return parts;
    }

    const auto uuid_opt = hpp::uuid::from_string(path.substr(first + 1, second - first - 1));
    if(!uuid_opt.has_value())
    {
        return parts;
    }

    parts.entity_uuid = uuid_opt.value();
    parts.component_path = path.substr(third + 1);
    parts.valid = true;
    return parts;
}

/**
 * @brief Drops a statement that keeps a whole component of `instance`'s own content its asset no
 *        longer has, wherever it was made.
 *
 * The instance's own list, and the lists above it that address it - an outer instance's copy of
 * its document's statements, an authoring root's adopted list. A document's file keeps it until
 * that document is saved again; each replay before then drops it again.
 */
void drop_stale_statement(entt::handle instance, const hpp::uuid& entity_uuid, const std::string& component_path)
{
    const auto drop = [&](prefab_statements& statements, const std::vector<hpp::uuid>& instance_path)
    {
        if(statements.has_override(instance_path, entity_uuid, component_path))
        {
            statements.remove_override(instance_path, entity_uuid, component_path);
            ++dropped_stale_statements;
        }
    };
    if(auto* own = instance.try_get<prefab_component>())
    {
        drop(own->local, {});
    }
    for_each_addressing_ancestor(instance,
                                 [&](entt::handle ancestor, const std::vector<hpp::uuid>& chain)
                                 {
                                     auto& ancestor_prefab = ancestor.get<prefab_component>();
                                     drop(ancestor_prefab.from_document, chain);
                                     drop(ancestor_prefab.local, chain);
                                 });
}

/// The component path a replay decision is made on: "has_<component>" is decided as the
/// component itself.
auto replay_component_path(const serialization_path_parts& parts) -> hpp::string_view
{
    auto component_path = parts.component_path;
    if(component_path.starts_with("has_"))
    {
        component_path.remove_prefix(4);
    }
    return component_path;
}

/// Whether a component path addresses a nested instance's own prefab bookkeeping - the link
/// itself rather than the entity's contents, which the document that owns the instance
/// states outright.
auto is_prefab_bookkeeping_component(hpp::string_view component_path) -> bool
{
    if(component_path.starts_with("has_"))
    {
        component_path.remove_prefix(4);
    }

    return component_path.starts_with("prefab_component");
}

/// Descendants of an instance whose prefab uid is in `wanted`, without descending into a
/// deeper instance - those belong to another asset and are keyed in its uid space.
void collect_entities_by_prefab_uid(entt::handle obj,
                                    const std::set<hpp::uuid>& wanted,
                                    std::vector<entt::handle>& out,
                                    bool is_subtree_root)
{
    if(!obj)
    {
        return;
    }

    if(!is_subtree_root)
    {
        if(obj.all_of<prefab_component>())
        {
            return;
        }

        if(const auto* id_comp = obj.try_get<prefab_id_component>())
        {
            if(wanted.count(id_comp->id) != 0u)
            {
                out.push_back(obj);
                return;
            }
        }
    }

    if(auto* trans_comp = obj.try_get<transform_component>())
    {
        for(auto child : trans_comp->get_children())
        {
            collect_entities_by_prefab_uid(child, wanted, out, false);
        }
    }
}

/**
 * @brief Whether a component path is a nested instance root's placement, or on the way to it.
 *
 * Local position and rotation of an instance root belong to whoever *placed* the instance.
 * For a top-level instance that is the scene, and its own asset never restates them - the
 * "implicit override". For a nested instance the placer is the containing document, and the
 * same implicit rule from the nested asset's side means that if the container did not restate
 * them either, nothing could ever put a nested instance back where its container authored it.
 *
 * Scale and skew are deliberately not here: those follow the nested asset unless overridden,
 * from either side. Nor is the parent link: a reparent made here has no override bookkeeping,
 * and restating it would undo the reparent on every sync.
 */
auto is_nested_root_placement_path(hpp::string_view component_path) -> bool
{
    constexpr hpp::string_view transform = "transform_component";
    constexpr hpp::string_view local = "transform_component/local_transform";
    constexpr hpp::string_view position = "transform_component/local_transform/position";
    constexpr hpp::string_view rotation = "transform_component/local_transform/rotation";

    // The two containers on the way down have to pass for the leaves to be reached at all;
    // scale and skew underneath them are still decided leaf by leaf.
    return component_path == transform || component_path == local || component_path.starts_with(position) ||
           component_path.starts_with(rotation);
}

/// A nested instance's overrides, split into the part the containing document authored and
/// the part that was added here. Only the second survives the document being replayed.


/// Every nested instance under `root`, at any depth - unlike collect_nested_instance_roots,
/// which stops at the first one because each instance's own sync continues from there.

/// Nested instance roots directly inside one instance's content (not inside a deeper
/// instance) whose slot is among `slots`.
void collect_nested_instances_by_slot(entt::handle obj,
                                      const std::set<hpp::uuid>& slots,
                                      std::vector<entt::handle>& out,
                                      bool is_subtree_root)
{
    if(!obj)
    {
        return;
    }
    if(!is_subtree_root)
    {
        if(const auto* nested_prefab = obj.try_get<prefab_component>())
        {
            if(slots.count(nested_prefab->instance_id) != 0u)
            {
                out.push_back(obj);
            }
            return;
        }
    }
    if(auto* trans_comp = obj.try_get<transform_component>())
    {
        for(auto child : trans_comp->get_children())
        {
            collect_nested_instances_by_slot(child, slots, out, false);
        }
    }
}

/**
 * @brief Re-applies every removal stated about content under `root` after its replay.
 *
 * The mapping already kept the replayed document from recreating what it lists as removed. What
 * is left is content the document supplies that something *above* it removed - an outer
 * document, the scene - and the document's own newly stated removals of content a nested asset
 * supplies. Both are alive after the replay, and go.
 */
void apply_removal_statements(entt::handle root)
{
    const auto removals = collect_replay_removals(root);
    if(removals.removed_entities.empty() && removals.removed_instances.empty())
    {
        return;
    }

    std::vector<entt::handle> doomed;
    const auto collect_at = [&removals, &doomed](entt::handle instance_root, const std::vector<hpp::uuid>& chain)
    {
        std::set<hpp::uuid> wanted;
        for(const auto& removed : removals.removed_entities)
        {
            if(removed.instance_path == chain)
            {
                wanted.insert(removed.id);
            }
        }
        if(!wanted.empty())
        {
            collect_entities_by_prefab_uid(instance_root, wanted, doomed, true);
        }

        std::set<hpp::uuid> slots;
        for(const auto& removed : removals.removed_instances)
        {
            if(removed.instance_path == chain)
            {
                slots.insert(removed.id);
            }
        }
        if(!slots.empty())
        {
            collect_nested_instances_by_slot(instance_root, slots, doomed, true);
        }
    };

    std::vector<hpp::uuid> chain;
    collect_at(root, chain);
    for_each_addressable_nested_root(root, chain, collect_at);

    for(auto& entity : doomed)
    {
        if(entity)
        {
            scene::destroy_entity(entity);
        }
    }
}

} // namespace

auto sync_prefab_instance(entt::handle instance) -> bool
{
    if(!instance)
    {
        return false;
    }

    auto* prefab_comp = instance.try_get<prefab_component>();
    auto* trans_comp = instance.try_get<transform_component>();
    if(prefab_comp == nullptr || trans_comp == nullptr || !prefab_comp->source)
    {
        return false;
    }

    const auto source = prefab_comp->source;

    auto parent = trans_comp->get_parent();
    const auto pos = trans_comp->get_position_local();
    const auto rot = trans_comp->get_rotation_local();

    // Copied, not referenced. prefab_component sets in_place_delete to false, so its pool
    // swaps elements on removal - and the load below both adds and removes prefab_components
    // while this callback is live.
    // What the replay must leave alone, relative to this instance and at every depth below it:
    // what was stated here (this root's local list, the local lists of the named instances
    // nested in it, an authoring root's adopted list above) and what the documents above state.
    // What it lets through of the nested content is what *this* document states - read from the
    // document as it loads, or from the live list for a file written before documents carried
    // one. Nothing is attributed afterwards; each list has one author.
    const replay_statements protect = collect_replay_statements(instance);
    std::vector<entt::handle> nested_roots;
    collect_nested_instance_roots(instance, nested_roots, true);
    const bool needs_override_tracking = !nested_roots.empty() || !protect.local.empty() || !protect.stated.empty();

    // Slot chains from this instance to each nested owner the filter meets, computed once.
    std::map<entt::entity, std::vector<hpp::uuid>> owner_paths;

    // Statements the replay found stale: entity uid and component path, dropped after the load.
    std::vector<std::pair<hpp::uuid, std::string>> stale_statements;

    // The components a statement keeps whole in this instance's own content - all a stale check
    // can concern. Usually none, and then the check is not installed: it would otherwise run for
    // every component an entity does not have.
    std::set<std::string, std::less<>> kept_whole_components;
    for(const auto* statements : {&protect.local, &protect.stated})
    {
        for(const auto& override_data : statements->overrides)
        {
            if(override_data.instance_path.empty() && override_data.component_path.find('/') == std::string::npos)
            {
                kept_whole_components.insert(override_data.component_path);
            }
        }
    }

    serialization::path_context path_ctx;
    serialization::path_context* old_ctx = serialization::get_path_context();
    if(needs_override_tracking)
    {
        // The slot chain from this instance to a nested one, worked out once per replay.
        const auto owner_path_of = [&owner_paths, instance](entt::handle owner) -> const std::vector<hpp::uuid>*
        {
            if(const auto cached = owner_paths.find(owner.entity()); cached != owner_paths.end())
            {
                return &cached->second;
            }
            std::vector<hpp::uuid> chain;
            if(!instance_path_between(instance, owner, chain))
            {
                return nullptr;
            }
            return &owner_paths.emplace(owner.entity(), std::move(chain)).first->second;
        };

        // What the replayed document states about the content it nests.
        const auto document_statements_of = [instance]() -> const prefab_statements*
        {
            auto& load_ctx = get_load_context();
            if(load_ctx.has_document_statements)
            {
                return &load_ctx.document_statements;
            }
            const auto* own = instance.try_get<prefab_component>();
            return own != nullptr ? &own->from_document : nullptr;
        };

        path_ctx.should_serialize_property_callback =
            [&protect, owner_path_of, document_statements_of](const std::string& property_path)
        {
            const auto parts = split_serialization_path(property_path);
            if(!parts.valid)
            {
                return true;
            }
            const auto component_path = replay_component_path(parts);

            auto& load_ctx = get_load_context();
            const auto owner = load_ctx.current_nested_owner;
            if(!owner)
            {
                // This instance's own content: what is stated here or above stays; the rest
                // is the document's to restate. Protection is on-or-above: an override on one
                // field must not shield its siblings, so the level above passes and each field
                // decides for itself.
                return !protect.local.has_override_on_or_above({}, parts.entity_uuid, component_path) &&
                       !protect.stated.has_override_on_or_above({}, parts.entity_uuid, component_path);
            }

            // Content of an instance nested in this one - the document's snapshot of it. Its
            // prefab_component is let through regardless: link, slot and the document's copy
            // of that instance's own list, which loads before anything it has to filter.
            if(is_prefab_bookkeeping_component(component_path))
            {
                return true;
            }
            if(!owner.all_of<prefab_component>())
            {
                return false;
            }
            const auto* owner_path = owner_path_of(owner);
            if(owner_path == nullptr)
            {
                return false;
            }

            // Content this document introduced inside the nested instance: its record is the
            // document's content, applied unless something stated here or above keeps it.
            if(load_ctx.current_record_is_own_content)
            {
                return !protect.local.has_override_on_or_above(*owner_path, parts.entity_uuid, component_path) &&
                       !protect.stated.has_override_on_or_above(*owner_path, parts.entity_uuid, component_path);
            }

            // Stated here, or by a document above this one: kept, whatever this document says.
            // On-or-above, for the same reason as above: a local position override on a nested
            // root must not keep the document's scale out of the same transform.
            if(protect.local.has_override_on_or_above(*owner_path, parts.entity_uuid, component_path) ||
               protect.stated.has_override_on_or_above(*owner_path, parts.entity_uuid, component_path))
            {
                return false;
            }

            // A nested root's placement is the containing document's to restate.
            const auto* owner_id = owner.try_get<prefab_id_component>();
            if(owner_id != nullptr && owner_id->id == parts.entity_uuid &&
               is_nested_root_placement_path(component_path))
            {
                return true;
            }

            const auto* document = document_statements_of();
            return document != nullptr &&
                   document->has_override_touching(*owner_path, parts.entity_uuid, component_path);
        };

        // This instance's own content, whose document is its source: a statement here or above
        // that keeps a whole component of it - the check for one gone stale.
        if(!kept_whole_components.empty())
        {
            path_ctx.is_property_kept_whole_callback =
                [&protect, &kept_whole_components](const std::string& property_path)
            {
                // By name first, which settles almost every call without parsing the path.
                const auto name_start = property_path.rfind('/');
                auto component = hpp::string_view(property_path).substr(name_start == std::string::npos ? 0 : name_start + 1);
                if(component.starts_with("has_"))
                {
                    component.remove_prefix(4);
                }
                if(!kept_whole_components.contains(component))
                {
                    return false;
                }
                const auto parts = split_serialization_path(property_path);
                if(!parts.valid || get_load_context().current_nested_owner)
                {
                    return false;
                }
                const std::string component_path(replay_component_path(parts));
                return protect.local.has_override({}, parts.entity_uuid, component_path) ||
                       protect.stated.has_override({}, parts.entity_uuid, component_path);
            };
            path_ctx.on_stale_property_callback = [&stale_statements](const std::string& property_path)
            {
                const auto parts = split_serialization_path(property_path);
                if(parts.valid)
                {
                    stale_statements.emplace_back(parts.entity_uuid, std::string(replay_component_path(parts)));
                }
            };
        }

        // Only a nested instance's content can be removed by the document: a statement here or
        // above keeps what is live, and this instance's own content is the document itself.
        path_ctx.is_property_stated_whole_callback =
            [&protect, owner_path_of, document_statements_of](const std::string& property_path)
        {
            const auto parts = split_serialization_path(property_path);
            const auto& load_ctx = get_load_context();
            const auto owner = load_ctx.current_nested_owner;
            if(!parts.valid || !owner || load_ctx.current_record_is_own_content || !owner.all_of<prefab_component>())
            {
                return false;
            }
            const auto component_path = replay_component_path(parts);
            const auto* owner_path = owner_path_of(owner);
            const auto* document = document_statements_of();
            if(owner_path == nullptr || document == nullptr ||
               protect.local.has_override_on_or_above(*owner_path, parts.entity_uuid, component_path) ||
               protect.stated.has_override_on_or_above(*owner_path, parts.entity_uuid, component_path))
            {
                return false;
            }
            return document->has_override(*owner_path, parts.entity_uuid, std::string(component_path));
        };
        path_ctx.enable_recording();
        serialization::set_path_context(&path_ctx);
    }

    // APPLOG_TRACE("Syncing prefab instance: {}", source.id());

    // The replay cascades into the nested instances below, once the removals stated about
    // them have been re-applied - not before, from inside the load. Unless a caller deferred
    // the cascade itself: then this is a replay of one document, and the caller's to follow up.
    const bool cascade_deferred_by_caller = is_nested_sync_deferred();
    bool loaded = false;
    {
        // Scoped to the load alone: the cascade below has to run with the caller's flag, or
        // every nested sync would read this one's deferral as its caller's and stop a level
        // short.
        const scoped_deferred_nested_sync defer_nested;
        loaded = scene::instantiate_out(*instance.registry(), source, instance, false);
    }

    if(loaded && instance)
    {
        auto& new_trans = instance.get<transform_component>();
        new_trans.set_position_local(pos);
        new_trans.set_rotation_local(rot);
        new_trans.set_parent(parent, false);
    }

    if(needs_override_tracking)
    {
        serialization::set_path_context(old_ctx);
    }

    // Before the cascade, so the nested instances' replays do not meet them either.
    for(const auto& [entity_uuid, component_path] : stale_statements)
    {
        drop_stale_statement(instance, entity_uuid, component_path);
    }

    if(loaded && instance)
    {
        apply_removal_statements(instance);
        if(!cascade_deferred_by_caller)
        {
            sync_nested_prefab_instances(instance);
        }
    }

    return loaded;
}

auto sync_nested_prefab_instances(entt::handle root) -> size_t
{
    if(!root)
    {
        return 0;
    }

    // Collected before syncing: a sync rebuilds the subtree it targets, so walking and
    // mutating at the same time would iterate a hierarchy being rewritten underneath.
    std::vector<entt::handle> nested;
    collect_nested_instance_roots(root, nested, true);

    size_t synced = 0;
    for(auto& instance : nested)
    {
        if(instance && sync_prefab_instance(instance))
        {
            ++synced;
        }
    }
    return synced;
}

auto sync_all_prefab_instances(entt::registry& registry) -> size_t
{
    std::vector<entt::handle> roots;
    registry.view<root_component, transform_component>().each(
        [&](auto e, auto&&, auto&&)
        {
            roots.emplace_back(registry, e);
        });

    size_t synced = 0;
    for(auto& root : roots)
    {
        if(!root)
        {
            continue;
        }

        // A root that is itself an instance has to be synced here - sync_nested_prefab_instances
        // deliberately skips the subtree root, which is the only difference between a scene
        // and a single-rooted prefab.
        if(root.all_of<prefab_component>() && sync_prefab_instance(root))
        {
            ++synced;
        }

        // Walked afterwards regardless. Syncing the root normally cascades into its nesting
        // (load_from_prefab_out refreshes what it loads), but only when that sync actually
        // ran - it does nothing for an instance with no source, or one refused by the cycle
        // guard. Re-walking costs a reload of instances already refreshed, which is
        // idempotent, and guarantees the recursion does not depend on the step above having
        // succeeded.
        synced += sync_nested_prefab_instances(root);
    }

    return synced;
}

namespace
{
/// Logs why a prefab was not loaded, once per prefab and reason: every instance of it is refused again on every
/// sync, and one message for each would bury the rest of the log.
void log_refused_prefab(const hpp::uuid& uid, const std::string& problem)
{
    static std::mutex mutex;
    static std::set<std::pair<hpp::uuid, std::string>> logged;
    const std::lock_guard<std::mutex> lock(mutex);
    if(logged.emplace(uid, problem).second)
    {
        APPLOG_ERROR("{}", problem);
    }
}

/// Refuses a prefab file this build does not load, saying why once: a newer layout, whose content this build would
/// save back over it as what it made of it, or a scene, which the prefab reader would read only part of.
template<typename Archive>
auto refuses_prefab_document(Archive& ar, const asset_handle<prefab>& pfb) -> bool
{
    const auto check = check_prefab_document(ar, pfb.id());
    if(check.problem.empty())
    {
        return false;
    }
    log_refused_prefab(pfb.uid(), check.problem);
    return true;
}
} // namespace

auto load_from_prefab_out(const asset_handle<prefab>& pfb,
                          entt::registry& registry,
                          entt::handle& obj) -> bool
{
    // Nothing to load over: a fresh instantiate rather than a sync.
    const bool fresh = !obj;

    // Refuses re-entry for an asset already being expanded further up the chain.
    scoped_prefab_expansion expansion(pfb.uid());
    if(!expansion.entered())
    {
        return false;
    }

    // copy here to keep it alive
    auto prefab = pfb.get();
    const auto& buffer = prefab->buffer.data;

    // An empty document loads nothing, and must say so: a caller that takes "true" as "the
    // replay ran" goes on to re-derive state from a replay that never happened.
    if(buffer.empty())
    {
        return false;
    }
    bool result = false;
    try
    {
        bool refused = false;
        bool pushed = false;
        serialization::read_document(buffer.data(),
                                     buffer.size(),
                                     [&](auto& ar)
                                     {
                                         if(refuses_prefab_document(ar, pfb))
                                         {
                                             refused = true;
                                             return;
                                         }
                                         pushed = push_load_context(registry);
                                         get_load_context().document_uid = pfb.uid();
                                         // Scopes the prefab-uid mapping to this instance. Records inside the
                                         // frame resolve against the subtree recorded below and nothing else.
                                         scoped_instance_frame frame;
                                         add_to_uid_mapping(obj);
                                         result = load_from_archive_start(ar, registry, obj);
                                         cleanup_uid_mapping();
                                     });
        if(refused)
        {
            return false;
        }
        if(get_load_context().saw_unqualified_ids)
        {
            qualify_legacy_prefab_ids(obj, pfb.uid(), true);
        }
        if(!get_load_context().legacy_overrides.empty())
        {
            convert_legacy_override_state(registry, obj, pfb.uid());
        }
        // Read before the pop: pop_load_context destroys the context.
        const bool nesting_resolved = get_load_context().nesting_resolved;
        prefab_statements document_statements = std::move(get_load_context().document_statements);
        pop_load_context(pushed);
        if(result && obj)
        {
            auto& pfb_comp = obj.get_or_emplace<prefab_component>();
            pfb_comp.source = pfb;
            // The document's own statements, replaced wholesale: one author, and this is it.
            pfb_comp.from_document = std::move(document_statements);
            convert_positional_script_overrides_under(obj);
            // Same staleness as in load_from_prefab: refresh anything nested against
            // its own asset rather than trusting this one's snapshot of it - unless the
            // document says a bake already did exactly that, or the caller is going to do
            // it itself once it has restored what belongs to the instance.
            if((!nesting_resolved || !can_trust_resolved_marker()) && !is_nested_sync_deferred())
            {
                sync_nested_prefab_instances(obj);
            }
        }
    }
    catch(const std::exception& e)
    {
        result = false;
        log_refused_prefab(pfb.uid(), describe_broken_document(document_kind::prefab, pfb.id(), e.what()));
    }
    return result;
}

void regenerate_entity_uids(entt::handle obj)
{
    auto& id_comp = obj.get_or_emplace<id_component>();
    id_comp.regenerate_id();
    if(auto transform = obj.try_get<transform_component>())
    {
        for(auto child : transform->get_children())
        {
            regenerate_entity_uids(child);
        }
    }
}

auto load_from_prefab(const asset_handle<prefab>& pfb, entt::registry& registry) -> entt::handle
{
    // Refuses re-entry for an asset already being expanded further up the chain.
    scoped_prefab_expansion expansion(pfb.uid());
    if(!expansion.entered())
    {
        return {};
    }

    entt::handle obj;

    // copy here to keep it alive
    auto prefab = pfb.get();
    const auto& buffer = prefab->buffer.data;
    if(buffer.empty())
    {
        return obj;
    }
    try
    {
        bool refused = false;
        bool pushed = false;
        serialization::read_document(buffer.data(),
                                     buffer.size(),
                                     [&](auto& ar)
                                     {
                                         if(refuses_prefab_document(ar, pfb))
                                         {
                                             refused = true;
                                             return;
                                         }
                                         // Pushed here rather than inside load_from_archive_start so the
                                         // document's nesting_resolved flag can be read before the context
                                         // is destroyed.
                                         pushed = push_load_context(registry);
                                         get_load_context().document_uid = pfb.uid();
                                         obj = load_from_archive_impl(ar, registry, true);
                                     });
        if(refused)
        {
            return obj;
        }
        if(get_load_context().saw_unqualified_ids)
        {
            qualify_legacy_prefab_ids(obj, pfb.uid(), true);
        }
        if(!get_load_context().legacy_overrides.empty())
        {
            convert_legacy_override_state(registry, obj, pfb.uid());
        }
        const bool nesting_resolved = get_load_context().nesting_resolved;
        prefab_statements document_statements = std::move(get_load_context().document_statements);
        pop_load_context(pushed);
        if(obj)
        {
            regenerate_entity_uids(obj);
            auto& pfb_comp = obj.get_or_emplace<prefab_component>();
            pfb_comp.source = pfb;
            pfb_comp.from_document = std::move(document_statements);
            convert_positional_script_overrides_under(obj);
            // This asset carries a snapshot of anything nested inside it, taken when it
            // was last saved - so it is stale the moment that inner asset is edited.
            // Refresh each nested instance against its own asset, unless a bake has
            // already resolved them and said so.
            if(!nesting_resolved || !can_trust_resolved_marker())
            {
                sync_nested_prefab_instances(obj);
            }
        }
    }
    catch(const std::exception& e)
    {
        log_refused_prefab(pfb.uid(), describe_broken_document(document_kind::prefab, pfb.id(), e.what()));
    }
    return obj;
}

auto has_prefab_component(const entt::const_handle& obj) -> bool
{

    if(!obj.valid())
    {
        return false;
    }
    if(obj.all_of<prefab_component>())
    {
        return true;
    }
    
    if(auto transform_comp = obj.try_get<transform_component>())
    {
        for(auto child : transform_comp->get_children())
        {
            if(has_prefab_component(child))
            {
                return true;
            }
        }
    }
    return false;
}

namespace
{

/// The names a copy document gives its clone mode and identity: readable, since a clipboard holds them.
constexpr const char* CLONE_OBJECT_NAME = "object";
constexpr const char* CLONE_PREFAB_INSTANCE_NAME = "prefab_instance";
constexpr const char* CLONE_ENTITY_IDS_NAME = "entity_ids";
constexpr const char* CLONE_UUIDS_NAME = "uuids";

/// Whether any of the hierarchies is or holds a prefab instance: their copy then keeps the prefab ids at and below each
/// instance root inside it.
auto has_any_prefab_instance(const std::vector<entt::const_handle>& roots) -> bool
{
    return std::any_of(roots.begin(),
                       roots.end(),
                       [](const entt::const_handle& root)
                       {
                           return has_prefab_component(root);
                       });
}

/// The roots none of the others contains, in their order, each once: a record must be written once per copy.
auto keep_top_level_roots(const std::vector<entt::const_handle>& roots) -> std::vector<entt::const_handle>
{
    std::vector<entt::const_handle> top_level;
    for(const auto& root : roots)
    {
        const bool is_inside_another = std::any_of(roots.begin(),
                                                   roots.end(),
                                                   [&](const entt::const_handle& other)
                                                   {
                                                       return other != root && is_parent(other, root);
                                                   });
        const bool is_listed = std::find(top_level.begin(), top_level.end(), root) != top_level.end();
        if(root && !is_inside_another && !is_listed)
        {
            top_level.push_back(root);
        }
    }
    return top_level;
}

/// Every entity of the hierarchies, root by root, each root first and its descendants in the order its records are
/// written.
auto flatten_roots(const std::vector<entt::const_handle>& roots) -> std::vector<entity_data<entt::const_handle>>
{
    std::vector<entity_data<entt::const_handle>> entities;
    for(const auto& root : roots)
    {
        flatten_hierarchy(root, entities);
    }
    return entities;
}

/**
 * @brief What a copied root becomes once loaded.
 *
 * The root itself is nobody's slot: it is an addition to whatever contains it, and only becomes a slot when that
 * container is written as a prefab. Which of the instances nested below it keep their slots is decided by whose slots
 * they are - see reconcile_cloned_slots.
 */
void settle_cloned_root(entt::handle root)
{
    if(!root)
    {
        return;
    }
    std::vector<hpp::uuid> instance_chain;
    if(auto* prefab_comp = root.try_get<prefab_component>())
    {
        prefab_comp->instance_id = {};
        prefab_comp->instance_document = {};
        instance_chain.push_back(prefab_comp->source.uid());
    }
    reconcile_cloned_slots(root, std::move(instance_chain));
}

/// The clone mode a copy document names, or none for a name this build does not know.
auto parse_clone_mode(const std::string& name) -> clone_mode_t
{
    if(name == CLONE_OBJECT_NAME)
    {
        return clone_mode_t::cloning_object;
    }
    if(name == CLONE_PREFAB_INSTANCE_NAME)
    {
        return clone_mode_t::cloning_prefab_instance;
    }
    return clone_mode_t::none;
}

template<typename Archive>
void save_clone_to_archive(Archive& ar, const std::vector<entt::const_handle>& roots)
{
    // First, where a reader that looks only at the head finds it: the layout of the records.
    const uint32_t version = PREFAB_DOCUMENT_VERSION;
    try_save(ar, ser20::make_nvp("version", version));
    const auto& save_ctx = get_save_context();
    const std::string clone_name = save_ctx.get_clone_mode() == clone_mode_t::cloning_prefab_instance ? CLONE_PREFAB_INSTANCE_NAME
                                                                                                       : CLONE_OBJECT_NAME;
    const std::string identity_name = save_ctx.writes_entity_ids() ? CLONE_ENTITY_IDS_NAME : CLONE_UUIDS_NAME;
    try_save(ar, ser20::make_nvp("clone", clone_name));
    try_save(ar, ser20::make_nvp("identity", identity_name));
    // One list for every root, so a reference from one copied root to another lands on the other's copy.
    write_record_list(ar, flatten_roots(roots));
    std::vector<clone_root_record<entt::const_handle>> records;
    records.reserve(roots.size());
    for(const auto& root : roots)
    {
        records.push_back({root});
    }
    try_save(ar, ser20::make_nvp("roots", records));
}

/// Reads a copy document's header into the load context; false, with the reason logged, when it cannot be read.
template<typename Archive>
auto read_clone_header(Archive& ar, load_context& load_ctx) -> bool
{
    const auto version = read_archive_version(ar);
    if(!is_readable_prefab_version(version))
    {
        APPLOG_ERROR("A copy of entities in layout {} cannot be read by this build, which reads {}.",
                     version,
                     describe_readable_versions(PREFAB_DOCUMENT_VERSION));
        return false;
    }
    std::string clone_name;
    std::string identity_name;
    try_load(ar, ser20::make_nvp("clone", clone_name));
    try_load(ar, ser20::make_nvp("identity", identity_name));
    load_ctx.clone_mode = parse_clone_mode(clone_name);
    if(load_ctx.clone_mode == clone_mode_t::none || (identity_name != CLONE_ENTITY_IDS_NAME && identity_name != CLONE_UUIDS_NAME))
    {
        APPLOG_ERROR("A copy of entities names a clone mode or identity this build does not know ({}, {}).",
                     clone_name,
                     identity_name);
        return false;
    }
    load_ctx.identity = identity_name == CLONE_UUIDS_NAME ? clone_identity::uuids : clone_identity::entity_ids;
    return true;
}

/// Restores the load context fields a copy document sets, for a context shared with an outer load.
struct clone_load_state
{
    clone_mode_t clone_mode{};
    clone_identity identity{};
    load_context::record_list records;
};

template<typename Archive>
auto load_clone_from_archive(Archive& ar, entt::registry& registry) -> std::vector<entt::handle>
{
    std::vector<entt::handle> roots;
    const bool pushed = push_load_context(registry);
    auto& load_ctx = get_load_context();
    clone_load_state outer{load_ctx.clone_mode, load_ctx.identity, std::move(load_ctx.records)};
    // Caught here, so the context is always restored and popped: a context left pushed would swallow every later load.
    try
    {
        if(read_clone_header(ar, load_ctx))
        {
            load_ctx.records = read_record_list_entries(ar);
            std::vector<clone_root_record<entt::handle>> records;
            try_load(ar, ser20::make_nvp("roots", records));
            roots.reserve(records.size());
            for(const auto& record : records)
            {
                if(record.root)
                {
                    roots.push_back(record.root);
                }
            }
        }
    }
    catch(const std::exception& e)
    {
        APPLOG_ERROR("Failed to load a copy of entities: {}", e.what());
    }
    load_ctx.clone_mode = outer.clone_mode;
    load_ctx.identity = outer.identity;
    load_ctx.records = std::move(outer.records);
    // The post-load callbacks run here, over every entity of every root.
    pop_load_context(pushed);
    for(auto& root : roots)
    {
        settle_cloned_root(root);
    }
    return roots;
}

} // namespace

void save_clone_to_stream(std::ostream& stream, const std::vector<entt::const_handle>& given_roots, clone_identity identity)
{
    const auto roots = keep_top_level_roots(given_roots);
    if(!stream.good() || roots.empty())
    {
        return;
    }
    const bool pushed = push_save_context();
    auto& save_ctx = get_save_context();
    const auto outer_mode = std::exchange(save_ctx.clone_mode,
                                          has_any_prefab_instance(roots) ? clone_mode_t::cloning_prefab_instance
                                                                         : clone_mode_t::cloning_object);
    const auto outer_identity = std::exchange(save_ctx.identity, identity);
    const bool outer_to_prefab = std::exchange(save_ctx.to_prefab, false);
    if(save_ctx.registry == nullptr)
    {
        save_ctx.registry = roots.front().registry();
    }
    try
    {
        serialization::write_document(stream, [&](auto& ar) { save_clone_to_archive(ar, roots); });
    }
    catch(const std::exception& e)
    {
        APPLOG_ERROR("Failed to save a copy of entities: {}", e.what());
    }
    save_ctx.clone_mode = outer_mode;
    save_ctx.identity = outer_identity;
    save_ctx.to_prefab = outer_to_prefab;
    pop_save_context(pushed);
}

auto load_clone_from_view(hpp::string_view view, entt::registry& registry) -> std::vector<entt::handle>
{
    if(view.empty())
    {
        return {};
    }
    try
    {
        return serialization::read_document(view, [&](auto& ar) { return load_clone_from_archive(ar, registry); });
    }
    catch(const std::exception& e)
    {
        APPLOG_ERROR("Failed to load a copy of entities: {}", e.what());
    }
    return {};
}

void clone_entity_from_stream(entt::const_handle src_obj, entt::handle& dst_obj)
{
    std::stringstream stream;
    {
        // This buffer is written and read back a few lines below and then discarded: only the
        // engine reads it, so it is a binary document.
        serialization::scoped_output_format binary(serialization::output_format::binary);
        save_clone_to_stream(stream, {src_obj}, clone_identity::entity_ids);
    }
    const auto roots = load_clone_from_view(stream.str(), *dst_obj.registry());
    dst_obj = roots.empty() ? entt::handle{} : roots.front();
}

void save_to_stream(std::ostream& stream, const scene& scn)
{
    if(stream.good())
    {
        // APPLOG_INFO_PERF(std::chrono::microseconds);

        try
        {
            serialization::write_document(stream, [&](auto& ar) { save_to_archive(ar, *scn.registry); });
        }
        catch(const std::exception& e)
        {
            APPLOG_ERROR("Failed to save scene to stream: {}", e.what());
        }
    }
}
void save_to_file(const std::string& absolute_path, const scene& scn)
{
    // APPLOG_INFO_PERF(std::chrono::microseconds);

    std::ofstream stream(absolute_path);
    save_to_stream(stream, scn);
}
auto load_from_view(hpp::string_view view, scene& scn) -> bool
{
    if(view.empty())
    {
        return false;
    }
    try
    {
        return serialization::read_document(view, [&](auto& ar) { return load_from_archive(ar, *scn.registry, {}); });
    }
    catch(const std::exception& e)
    {
        APPLOG_ERROR("{}", describe_broken_document(document_kind::scene, {}, e.what()));
    }
    return false;
}

auto load_from_stream(std::istream& stream, scene& scn) -> bool
{
    if(!stream.good())
    {
        return false;
    }
    stream.seekg(0);
    try
    {
        return serialization::read_document(stream,
                                            [&](auto& ar) { return load_from_archive(ar, *scn.registry, {}); });
    }
    catch(const std::exception& e)
    {
        APPLOG_ERROR("{}", describe_broken_document(document_kind::scene, {}, e.what()));
    }
    return false;
}

auto load_from_file(const std::string& absolute_path, scene& scn) -> bool
{
    fs::file_istream input(absolute_path);
    if(!input.is_open())
    {
        return false;
    }
    return load_from_stream(input, scn);
}

namespace
{
/// Waits for a scene file. The returned copy keeps it alive while it is read.
auto wait_for_scene_file(const asset_handle<scene_prefab>& pfb) -> std::shared_ptr<scene_prefab>
{
    APP_SCOPE_PERF("Scene/Load/Wait File");
    return pfb.get();
}

/**
 * @brief Reads a scene asset's file into a registry, next to what is in it.
 *
 * The file is parsed and checked first, and @p clear runs only once it is known to be readable, so a refused file
 * leaves what is open as it was.
 * @return False, with the reason logged, when the file is empty, cannot be parsed, is refused, or fails partway.
 */
auto read_scene_file(const asset_handle<scene_prefab>& pfb, entt::registry& registry, const std::function<void()>& clear)
    -> bool
{
    const auto file = wait_for_scene_file(pfb);
    const auto& buffer = file->buffer.data;
    if(buffer.empty())
    {
        APPLOG_ERROR("{}", describe_empty_document(document_kind::scene, pfb.id()));
        return false;
    }
    try
    {
        return serialization::read_document(buffer.data(),
                                            buffer.size(),
                                            [&](auto& ar) { return load_from_archive(ar, registry, pfb.id(), clear); });
    }
    catch(const std::exception& e)
    {
        APPLOG_ERROR("{}", describe_broken_document(document_kind::scene, pfb.id(), e.what()));
    }
    return false;
}

/**
 * @brief The last check of each prefab file, kept while that file is loaded.
 *
 * The content browser asks for the layout of every prefab it shows, every frame, and a check parses the whole file.
 * An entry holds for the loaded file it was made from, while that file's buffer and key are the ones checked.
 */
class prefab_check_cache
{
public:
    /// The layout of a prefab's file, and why this build does not load it, if it does not.
    auto check(const asset_handle<prefab>& pfb) -> document_check
    {
        const auto file = pfb.get();
        const auto key = pfb.id();
        const auto uid = pfb.uid();
        if(auto cached = find(uid, file, key))
        {
            return *cached;
        }
        auto checked = check_file(*file, key);
        const std::lock_guard<std::mutex> lock(mutex_);
        entries_[uid] = {file, file->buffer.data.data(), file->buffer.data.size(), key, checked};
        return checked;
    }

private:
    struct entry
    {
        std::weak_ptr<prefab> file;
        const uint8_t* data{};
        size_t size{};
        std::string key;
        document_check check;
    };

    auto find(const hpp::uuid& uid, const std::shared_ptr<prefab>& file, const std::string& key)
        -> hpp::optional<document_check>
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(uid);
        if(it == entries_.end() || !is_current(it->second, file, key))
        {
            return hpp::nullopt;
        }
        return it->second.check;
    }

    static auto is_current(const entry& cached, const std::shared_ptr<prefab>& file, const std::string& key) -> bool
    {
        const auto& buffer = file->buffer.data;
        return cached.file.lock() == file && cached.data == buffer.data() && cached.size == buffer.size() &&
               cached.key == key;
    }

    static auto check_file(const prefab& file, hpp::string_view key) -> document_check
    {
        const auto& buffer = file.buffer.data;
        // An empty file loads nothing and holds nothing a save could lose: it is not refused.
        if(buffer.empty())
        {
            return {};
        }
        try
        {
            return serialization::read_document(buffer.data(),
                                                buffer.size(),
                                                [&](auto& ar) { return check_prefab_document(ar, key); });
        }
        catch(const std::exception& e)
        {
            return {UNKNOWN_DOCUMENT_VERSION, describe_broken_document(document_kind::prefab, key, e.what())};
        }
    }

    std::mutex mutex_;
    std::map<hpp::uuid, entry> entries_;
};

auto get_prefab_check_cache() -> prefab_check_cache&
{
    static prefab_check_cache cache;
    return cache;
}
} // namespace

auto describe_readable_versions(uint32_t newest) -> std::string
{
    if(newest == FIRST_DOCUMENT_VERSION)
    {
        return fmt::format("version {}", newest);
    }
    return fmt::format("versions {} to {}", FIRST_DOCUMENT_VERSION, newest);
}

auto is_readable_scene_version(uint32_t version) -> bool
{
    return version >= FIRST_DOCUMENT_VERSION && version <= SCENE_DOCUMENT_VERSION;
}

auto is_readable_prefab_version(uint32_t version) -> bool
{
    return version >= FIRST_DOCUMENT_VERSION && version <= PREFAB_DOCUMENT_VERSION;
}

auto read_document_version(hpp::string_view text) -> uint32_t
{
    try
    {
        return serialization::read_document(text, [&](auto& ar) { return read_archive_version(ar); });
    }
    catch(const std::exception&)
    {
        return UNKNOWN_DOCUMENT_VERSION;
    }
}

auto read_document_version(const asset_handle<scene_prefab>& pfb) -> uint32_t
{
    const auto file = wait_for_scene_file(pfb);
    const auto& buffer = file->buffer.data;
    return read_document_version(hpp::string_view(reinterpret_cast<const char*>(buffer.data()), buffer.size()));
}

auto read_document_version(const asset_handle<prefab>& pfb) -> uint32_t
{
    return get_prefab_check_cache().check(pfb).version;
}

auto find_document_problem(const asset_handle<scene_prefab>& pfb) -> std::string
{
    const auto file = wait_for_scene_file(pfb);
    const auto& buffer = file->buffer.data;
    if(buffer.empty())
    {
        return describe_empty_document(document_kind::scene, pfb.id());
    }
    try
    {
        return serialization::read_document(buffer.data(),
                                            buffer.size(),
                                            [&](auto& ar) { return check_scene_document(ar, pfb.id()).problem; });
    }
    catch(const std::exception& e)
    {
        return describe_broken_document(document_kind::scene, pfb.id(), e.what());
    }
}

auto find_document_problem(const asset_handle<prefab>& pfb) -> std::string
{
    return get_prefab_check_cache().check(pfb).problem;
}

auto load_from_prefab(const asset_handle<scene_prefab>& pfb, scene& scn) -> bool
{
    return read_scene_file(pfb,
                           *scn.registry,
                           [&scn]()
                           {
                               APP_SCOPE_PERF("Scene/Load/Unload");
                               scn.unload_except_persistent();
                           });
}

auto load_from_prefab(const asset_handle<scene_prefab>& pfb, entt::registry& registry) -> bool
{
    return read_scene_file(pfb, registry, {});
}

void clone_scene_from_stream(const scene& src_scene, scene& dst_scene)
{
    dst_scene.unload();

    auto& src = src_scene.registry;
    auto& dst = dst_scene.registry;

    // APPLOG_INFO_PERF(std::chrono::microseconds);

    // Every root goes through a throwaway buffer on its way across, read only by the engine:
    // a binary document. This is the edit-scene -> play-scene path, so it runs on every play press.
    serialization::scoped_output_format binary(serialization::output_format::binary);

    // One load context for the whole scene, not one per root.
    //
    // The roots are serialized separately, but an entity link that crosses from one root
    // into another is written as the target's uid and resolved through the context's uid
    // map. With a context per root that map only ever held the root being loaded, so a
    // cross-root link found nothing, fell through to "create a new entity", and the link
    // ended up aimed at an empty entity nothing else referenced - silently, on every play
    // press.
    //
    // Sharing the context turns the same path into a forward reference: the first mention
    // creates the entity and records its uid, and the record that actually defines it -
    // loaded with whichever root owns it - resolves to that same entity and fills it in.
    // That is already how a parent's "children" list works within a single root; it just
    // never spanned roots before.
    //
    // load_from_archive_start still pushes per root, but push_load_context returns false
    // when one is already active and the matching pop is then a no-op, so the inner calls
    // join this context instead of replacing it.
    //
    // A side effect worth knowing: the post-load callbacks now fire once with every
    // entity, the way a scene loaded from file does, instead of once per root.
    const bool pushed = push_load_context(*dst);

    src->view<root_component, transform_component>().each(
        [&](auto e, auto&& comp1, auto&& comp2)
        {
            std::stringstream ss;
            save_to_stream(ss, src_scene.create_handle(e));

            entt::registry& reg = *dst;
            load_from(ss, reg);
        });

    pop_load_context(pushed);
}
} // namespace unravel
