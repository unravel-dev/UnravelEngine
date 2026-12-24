#include "scene_change_recorder.h"

#include <engine/ecs/components/basic_component.h>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/meta/ecs/components/all_components.h>
#include <engine/meta/ecs/components/script_component.hpp>
#include <engine/scripting/ecs/components/script_component.h>

#include <hpp/utility/for_each.hpp>
#include <logging/logging.h>
#include <reflection/reflection.h>
#include <serialization/serialization.h>

#include <algorithm>
#include <sstream>
#include <tuple>
#include <type_traits>

namespace unravel
{
namespace
{

/// What a record does with one kind of component it saves and loads through the component's own save and load.
struct recorded_component_kind
{
    entt::id_type type{};
    /// The place of the kind in all_serializeable_components: a whole entity holds its components in this order.
    size_t order{};
    bool (*exists)(entt::handle){};
    bool (*add)(entt::handle){};
    bool (*remove)(entt::handle){};
    std::string (*save)(entt::handle){};
    bool (*load)(entt::handle, const std::string&){};
    entt::meta_type (*meta)(){};
    /// The prefab component: its content (an instance's overrides and removals) stays on entities that live on, and
    /// the edits that change it record and restore it themselves. A record compares and restores only whether the
    /// entity has one, and loads the content only into an entity that lacks it.
    bool is_content_kept{};
};

/// The component saved in the compact form that prefab overrides compare, so a record's saves compare the same way.
template<typename T>
auto save_recorded_component(entt::handle entity) -> std::string
{
    std::stringstream stream;
    const serialization::scoped_output_format format(serialization::output_format::compact);
    if(!component_meta<T>::save(entity, stream))
    {
        return {};
    }
    return stream.str();
}

template<typename T>
auto load_recorded_component(entt::handle entity, const std::string& state) -> bool
{
    std::stringstream stream(state);
    return component_meta<T>::load(entity, stream);
}

template<typename T>
auto resolve_recorded_component() -> entt::meta_type
{
    return entt::resolve<T>();
}

/// The id names the entity, and the transform and the scripts are recorded by parts of their own.
template<typename T>
constexpr bool is_recorded_apart =
    std::is_same_v<T, id_component> || std::is_same_v<T, transform_component> || std::is_same_v<T, script_component>;

auto get_recorded_component_kinds() -> const std::vector<recorded_component_kind>&
{
    static const auto kinds = []()
    {
        std::vector<recorded_component_kind> list;
        hpp::for_each_tuple_type<all_serializeable_components>(
            [&](auto index)
            {
                using ctype = std::tuple_element_t<decltype(index)::value, all_serializeable_components>;
                if constexpr(!is_recorded_apart<ctype>)
                {
                    list.push_back({entt::type_hash<ctype>::value(),
                                    list.size(),
                                    &component_meta<ctype>::exists,
                                    &component_meta<ctype>::add,
                                    &component_meta<ctype>::remove,
                                    &save_recorded_component<ctype>,
                                    &load_recorded_component<ctype>,
                                    &resolve_recorded_component<ctype>,
                                    std::is_same_v<ctype, prefab_component>});
                }
            });
        return list;
    }();
    return kinds;
}

auto find_component_kind(entt::id_type type) -> const recorded_component_kind*
{
    static const auto index = []()
    {
        std::unordered_map<entt::id_type, size_t> by_type;
        const auto& kinds = get_recorded_component_kinds();
        for(size_t i = 0; i < kinds.size(); ++i)
        {
            by_type.emplace(kinds[i].type, i);
        }
        return by_type;
    }();
    const auto it = index.find(type);
    return it != index.end() ? &get_recorded_component_kinds()[it->second] : nullptr;
}

auto get_entity_id(entt::const_handle entity) -> hpp::uuid
{
    const auto* id = entity ? entity.try_get<id_component>() : nullptr;
    return id != nullptr ? id->id : hpp::uuid{};
}

auto get_entity_name(entt::const_handle entity) -> std::string
{
    const auto* tag = entity ? entity.try_get<tag_component>() : nullptr;
    return tag != nullptr ? tag->name : std::string{};
}

void save_component(entt::handle entity, const recorded_component_kind& kind, recorded_entity_state& state)
{
    state.components.push_back({kind.type, kind.meta(), kind.exists(entity) ? kind.save(entity) : std::string{}});
}

void save_transform(entt::handle entity, recorded_entity_state& state)
{
    state.has_transform = true;
    const auto* transform = entity.try_get<transform_component>();
    if(transform == nullptr)
    {
        return;
    }
    state.local_transform = transform->get_transform_local();
    state.active = transform->is_active();
    const auto parent = transform->get_parent();
    state.parent = get_entity_id(parent);
    state.parent_entity = parent ? parent.entity() : entt::entity{entt::null};
    if(parent)
    {
        state.place = 0;
    }
    else if(const auto* root = entity.try_get<root_component>())
    {
        // The root's order, not its index among the roots: the index counts every root of the registry.
        state.place = root->order;
        state.group = root->group;
    }
}

void save_scripts(entt::handle entity, recorded_entity_state& state)
{
    state.has_scripts = true;
    state.scripts.clear();
    state.scripts_state.clear();
    const auto* scripts = entity.try_get<script_component>();
    state.has_script_component = scripts != nullptr;
    if(scripts == nullptr)
    {
        return;
    }
    state.scripts_state = save_recorded_component<script_component>(entity);
    for(const auto& script : scripts->get_script_components())
    {
        // A script queued for removal is already gone for the code that removed it.
        if(!is_live_script(script))
        {
            continue;
        }
        state.scripts.push_back(
            {script.slot, script.pinned->get_object().get_type().get_fullname(), save_script_values(entity, script)});
    }
}

/// Adds to @p state every part of the entity it does not hold yet. What code did not reach is as it was when the
/// record started, so a state completed late is still the state from before.
void complete_whole(entt::handle entity, recorded_entity_state& state)
{
    if(state.is_whole)
    {
        return;
    }
    for(const auto& kind : get_recorded_component_kinds())
    {
        if(state.find_component(kind.type) == nullptr && kind.exists(entity))
        {
            save_component(entity, kind, state);
        }
    }
    // A whole entity lists the components it has, in the order of the component list.
    state.components.erase(std::remove_if(state.components.begin(),
                                          state.components.end(),
                                          [](const recorded_component& component)
                                          {
                                              return component.state.empty();
                                          }),
                           state.components.end());
    std::sort(state.components.begin(),
              state.components.end(),
              [](const recorded_component& lhs, const recorded_component& rhs)
              {
                  return find_component_kind(lhs.type)->order < find_component_kind(rhs.type)->order;
              });
    if(!state.has_transform)
    {
        save_transform(entity, state);
    }
    if(!state.has_scripts)
    {
        save_scripts(entity, state);
    }
    state.is_whole = true;
}

auto save_whole(entt::handle entity) -> recorded_entity_state
{
    recorded_entity_state state;
    complete_whole(entity, state);
    return state;
}

/// The entity as it is now, holding the parts @p like holds.
auto save_like(entt::handle entity, const recorded_entity_state& like) -> recorded_entity_state
{
    if(like.is_whole)
    {
        return save_whole(entity);
    }
    recorded_entity_state state;
    for(const auto& component : like.components)
    {
        if(const auto* kind = find_component_kind(component.type))
        {
            save_component(entity, *kind, state);
        }
    }
    if(like.has_transform)
    {
        save_transform(entity, state);
    }
    if(like.has_scripts)
    {
        save_scripts(entity, state);
    }
    return state;
}

/// Exact: a change of any size is a change.
auto is_same_transform(const math::transform& lhs, const math::transform& rhs) -> bool
{
    return lhs.get_position() == rhs.get_position() && lhs.get_rotation() == rhs.get_rotation() &&
           lhs.get_scale() == rhs.get_scale() && lhs.get_skew() == rhs.get_skew();
}

auto is_same_place(const recorded_entity_state& lhs, const recorded_entity_state& rhs) -> bool
{
    return is_same_transform(lhs.local_transform, rhs.local_transform) && lhs.active == rhs.active &&
           lhs.parent == rhs.parent && lhs.place == rhs.place && lhs.group == rhs.group;
}

auto is_same_scripts(const recorded_entity_state& lhs, const recorded_entity_state& rhs) -> bool
{
    if(lhs.has_script_component != rhs.has_script_component || lhs.scripts_state != rhs.scripts_state ||
       lhs.scripts.size() != rhs.scripts.size())
    {
        return false;
    }
    for(size_t i = 0; i < lhs.scripts.size(); ++i)
    {
        if(lhs.scripts[i].slot != rhs.scripts[i].slot || lhs.scripts[i].state != rhs.scripts[i].state)
        {
            return false;
        }
    }
    return true;
}

/// Whether two saves of one component are the same. One whose content is kept (is_content_kept) is compared by
/// whether the entity has it.
auto is_same_component(const recorded_component& lhs, const recorded_component& rhs) -> bool
{
    if(lhs.type != rhs.type)
    {
        return false;
    }
    const auto* kind = find_component_kind(lhs.type);
    if(kind != nullptr && kind->is_content_kept)
    {
        return lhs.state.empty() == rhs.state.empty();
    }
    return lhs.state == rhs.state;
}

/// Whether two states of one entity, holding the same parts, are the same.
auto is_same_state(const recorded_entity_state& lhs, const recorded_entity_state& rhs) -> bool
{
    if(lhs.components.size() != rhs.components.size())
    {
        return false;
    }
    for(size_t i = 0; i < lhs.components.size(); ++i)
    {
        if(!is_same_component(lhs.components[i], rhs.components[i]))
        {
            return false;
        }
    }
    if(lhs.has_transform && !is_same_place(lhs, rhs))
    {
        return false;
    }
    return !lhs.has_scripts || is_same_scripts(lhs, rhs);
}

/// The entities of @p subtree_root's subtree, the root first, each before its children.
void collect_subtree(entt::handle subtree_root, std::vector<entt::handle>& out)
{
    out.push_back(subtree_root);
    if(const auto* transform = subtree_root.try_get<transform_component>())
    {
        for(const auto& child : transform->get_children())
        {
            if(child)
            {
                collect_subtree(child, out);
            }
        }
    }
}

using entity_lookup = std::unordered_map<hpp::uuid, entt::handle>;

auto find_parent(const entity_lookup& entities, const hpp::uuid& parent) -> entt::handle
{
    if(parent.is_nil())
    {
        return {};
    }
    const auto it = entities.find(parent);
    return it != entities.end() ? it->second : entt::handle{};
}

void restore_components(entt::handle entity, const recorded_entity_state& state)
{
    if(state.is_whole)
    {
        for(const auto& kind : get_recorded_component_kinds())
        {
            if(state.find_component(kind.type) == nullptr && kind.exists(entity))
            {
                kind.remove(entity);
            }
        }
    }
    for(const auto& component : state.components)
    {
        const auto* kind = find_component_kind(component.type);
        if(kind == nullptr)
        {
            continue;
        }
        if(component.state.empty())
        {
            if(kind->exists(entity))
            {
                kind->remove(entity);
            }
            continue;
        }
        if(kind->exists(entity))
        {
            if(kind->is_content_kept)
            {
                continue;
            }
        }
        else
        {
            kind->add(entity);
        }
        kind->load(entity, component.state);
    }
}

using placed_entities = std::vector<std::pair<entt::handle, const recorded_entity_state*>>;

/**
 * Every transform's values and parent; places among siblings come once every entity has its parent. Each entity that
 * changes parent is first taken out to the root, so no move is refused for putting an entity under its own descendant
 * on the way: two entities that swapped places in the hierarchy swap back.
 */
void restore_transforms(const placed_entities& placed, const entity_lookup& entities)
{
    std::vector<std::pair<transform_component*, entt::handle>> moves;
    for(const auto& [entity, state] : placed)
    {
        auto* transform = entity.try_get<transform_component>();
        if(transform == nullptr)
        {
            continue;
        }
        if(!is_same_transform(transform->get_transform_local(), state->local_transform))
        {
            transform->set_transform_local(state->local_transform);
        }
        if(transform->is_active() != state->active)
        {
            transform->set_active(state->active);
        }
        const auto parent = find_parent(entities, state->parent);
        if(transform->get_parent() != parent)
        {
            moves.emplace_back(transform, parent);
        }
    }
    for(const auto& [transform, parent] : moves)
    {
        if(transform->get_parent())
        {
            transform->set_parent({}, false);
        }
    }
    for(const auto& [transform, parent] : moves)
    {
        if(transform->get_parent() != parent)
        {
            transform->set_parent(parent, false);
        }
    }
}

void restore_scripts(entt::handle entity, const recorded_entity_state& state)
{
    if(!state.has_script_component)
    {
        component_meta<script_component>::remove(entity);
        return;
    }
    component_meta<script_component>::add(entity);
    auto& scripts = entity.get<script_component>();
    scripts.process_pending_deletions();

    std::vector<dotnet::object> gone;
    for(const auto& script : scripts.get_script_components())
    {
        const bool is_kept = std::any_of(state.scripts.begin(),
                                         state.scripts.end(),
                                         [&](const recorded_script& saved)
                                         {
                                             return saved.slot == script.slot;
                                         });
        if(script.pinned != nullptr && !is_kept)
        {
            gone.push_back(script.pinned->get_object());
        }
    }
    for(const auto& object : gone)
    {
        scripts.remove_script_component(object);
    }
    if(!gone.empty())
    {
        scripts.process_pending_deletions();
    }

    // A script already as saved, in its place, keeps its object; any other is loaded into its slot and place.
    for(size_t i = 0; i < state.scripts.size(); ++i)
    {
        const auto& saved = state.scripts[i];
        const auto& list = scripts.get_script_components();
        const bool is_in_place = i < list.size() && list[i].slot == saved.slot && list[i].pinned != nullptr &&
                                 save_script_values(entity, list[i]) == saved.state;
        if(!is_in_place)
        {
            replace_script(entity, scripts, saved.slot, i, saved.state);
        }
    }
}

auto save_child_order(entt::handle parent) -> recorded_child_order
{
    recorded_child_order order{get_entity_id(parent), parent.entity(), {}};
    if(const auto* transform = parent.try_get<transform_component>())
    {
        order.children.reserve(transform->get_children().size());
        for(const auto& child : transform->get_children())
        {
            order.children.push_back(get_entity_id(child));
        }
    }
    return order;
}

auto find_entity(const entity_lookup& entities, const hpp::uuid& id) -> entt::handle
{
    const auto it = entities.find(id);
    return it != entities.end() && it->second.valid() ? it->second : entt::handle{};
}

/// Each recorded parent's children in their recorded order; a child the order does not name stays after them.
void restore_child_orders(const std::vector<recorded_child_order>& orders, const entity_lookup& entities)
{
    for(const auto& order : orders)
    {
        auto parent = find_entity(entities, order.parent);
        auto* transform = parent ? parent.try_get<transform_component>() : nullptr;
        if(transform == nullptr)
        {
            continue;
        }
        std::unordered_map<hpp::uuid, size_t> rank;
        for(size_t i = 0; i < order.children.size(); ++i)
        {
            rank.emplace(order.children[i], i);
        }
        auto rank_of = [&](const entt::handle& child)
        {
            const auto it = rank.find(get_entity_id(child));
            return it != rank.end() ? it->second : order.children.size();
        };
        auto children = transform->get_children();
        std::stable_sort(children.begin(),
                         children.end(),
                         [&](const entt::handle& lhs, const entt::handle& rhs)
                         {
                             return rank_of(lhs) < rank_of(rhs);
                         });
        if(children != transform->get_children())
        {
            transform->set_children(children);
        }
    }
}

void restore_root_places(const placed_entities& placed)
{
    for(const auto& [entity, state] : placed)
    {
        if(!state->parent.is_nil())
        {
            continue;
        }
        const auto* root = entity.try_get<root_component>();
        if(root != nullptr && (root->order != state->place || root->group != state->group))
        {
            const auto order = state->place;
            const auto group = state->group;
            entity.registry()->patch<root_component>(entity.entity(),
                                                     [order, group](root_component& patched)
                                                     {
                                                         patched.order = order;
                                                         patched.group = group;
                                                     });
        }
    }
}

void destroy_entities(const std::vector<entt::handle>& doomed, const scene_change_set::destroy_hook& on_destroy)
{
    std::unordered_set<entt::entity> is_doomed;
    for(const auto& entity : doomed)
    {
        is_doomed.insert(entity.entity());
    }
    // Only the top of each doomed subtree is destroyed: its children go with it.
    std::vector<entt::handle> tops;
    for(const auto& entity : doomed)
    {
        bool is_top = true;
        for(auto above = entity.get<transform_component>().get_parent(); above;
            above = above.get<transform_component>().get_parent())
        {
            if(is_doomed.contains(above.entity()))
            {
                is_top = false;
                break;
            }
        }
        if(is_top)
        {
            tops.push_back(entity);
        }
    }
    for(auto& top : tops)
    {
        if(!top.valid())
        {
            continue;
        }
        if(on_destroy)
        {
            on_destroy(top);
        }
        scene::destroy_entity(top);
    }
}

auto is_entity_with_id(const entt::registry& registry, entt::entity entity, const hpp::uuid& id) -> bool
{
    if(entity == entt::null || !registry.valid(entity))
    {
        return false;
    }
    const auto* found = registry.try_get<id_component>(entity);
    return found != nullptr && found->id == id;
}

auto get_component_name(const recorded_component& component) -> std::string
{
    return component.meta ? entt::get_pretty_name(component.meta) : std::string("A component");
}

} // namespace

auto recorded_entity_state::find_component(entt::id_type type) const -> const recorded_component*
{
    const auto it = std::find_if(components.begin(),
                                 components.end(),
                                 [type](const recorded_component& component)
                                 {
                                     return component.type == type;
                                 });
    return it != components.end() ? &*it : nullptr;
}

void recorded_entity_state::add_missing_parts(const recorded_entity_state& other)
{
    if(is_whole)
    {
        return;
    }
    for(const auto& component : other.components)
    {
        if(find_component(component.type) == nullptr)
        {
            components.push_back(component);
        }
    }
    if(!has_transform && other.has_transform)
    {
        has_transform = true;
        local_transform = other.local_transform;
        active = other.active;
        parent = other.parent;
        parent_entity = other.parent_entity;
        place = other.place;
        group = other.group;
    }
    if(!has_scripts && other.has_scripts)
    {
        has_scripts = true;
        has_script_component = other.has_script_component;
        scripts_state = other.scripts_state;
        scripts = other.scripts;
    }
    is_whole = other.is_whole;
}

auto scene_change_set::empty() const -> bool
{
    return changes.empty() && orders_before.empty() && orders_after.empty();
}

auto scene_change_set::count_created() const -> size_t
{
    return static_cast<size_t>(std::count_if(changes.begin(),
                                             changes.end(),
                                             [](const recorded_entity_change& change)
                                             {
                                                 return !change.before && change.after;
                                             }));
}

auto scene_change_set::count_destroyed() const -> size_t
{
    return static_cast<size_t>(std::count_if(changes.begin(),
                                             changes.end(),
                                             [](const recorded_entity_change& change)
                                             {
                                                 return change.before && !change.after;
                                             }));
}

auto scene_change_set::count_changed() const -> size_t
{
    return static_cast<size_t>(std::count_if(changes.begin(),
                                             changes.end(),
                                             [](const recorded_entity_change& change)
                                             {
                                                 return change.before && change.after;
                                             }));
}

void scene_change_set::restore_before(const destroy_hook& on_destroy) const
{
    restore(false, on_destroy);
}

void scene_change_set::restore_after(const destroy_hook& on_destroy) const
{
    restore(true, on_destroy);
}

void scene_change_set::merge_earlier(const scene_change_set& earlier)
{
    std::unordered_map<hpp::uuid, size_t> index_of;
    index_of.reserve(changes.size());
    for(size_t i = 0; i < changes.size(); ++i)
    {
        index_of.emplace(changes[i].id, i);
    }
    for(const auto& was : earlier.changes)
    {
        const auto it = index_of.find(was.id);
        if(it == index_of.end())
        {
            changes.push_back(was);
            continue;
        }
        // A part only one of the records reached did not change in the other.
        auto& change = changes[it->second];
        auto before = was.before;
        if(before && change.before)
        {
            before->add_missing_parts(*change.before);
        }
        change.before = std::move(before);
        if(change.after && was.after)
        {
            change.after->add_missing_parts(*was.after);
        }
    }
    for(const auto& [id, entity] : earlier.known_entities)
    {
        known_entities.emplace(id, entity);
    }
}

auto scene_change_set::find_entities(bool is_at_after) const -> std::unordered_map<hpp::uuid, entt::handle>
{
    entity_lookup found;
    if(registry == nullptr)
    {
        return found;
    }
    std::unordered_set<hpp::uuid> absent;
    for(const auto& change : changes)
    {
        if(!(is_at_after ? change.after : change.before))
        {
            absent.insert(change.id);
        }
    }
    std::unordered_set<hpp::uuid> missing;
    auto find = [&](const hpp::uuid& id, entt::entity hint)
    {
        if(id.is_nil() || found.contains(id) || absent.contains(id) || missing.contains(id))
        {
            return;
        }
        const auto known = known_entities.find(id);
        for(const auto candidate : {known != known_entities.end() ? known->second : entt::entity{entt::null}, hint})
        {
            if(is_entity_with_id(*registry, candidate, id))
            {
                found.emplace(id, entt::handle(*registry, candidate));
                return;
            }
        }
        missing.insert(id);
    };
    for(const auto& change : changes)
    {
        find(change.id, entt::null);
        for(const auto* state : {change.before ? &*change.before : nullptr, change.after ? &*change.after : nullptr})
        {
            if(state != nullptr && state->has_transform)
            {
                find(state->parent, state->parent_entity);
            }
        }
    }
    for(const auto* orders : {&orders_before, &orders_after})
    {
        for(const auto& order : *orders)
        {
            find(order.parent, order.parent_entity);
        }
    }
    // Only what moved since the record, or was never seen by it, costs a pass over the registry.
    if(!missing.empty())
    {
        registry->view<id_component>().each(
            [&](entt::entity entity, const id_component& id)
            {
                if(missing.contains(id.id))
                {
                    found.emplace(id.id, entt::handle(*registry, entity));
                }
            });
    }
    for(const auto& [id, entity] : found)
    {
        known_entities[id] = entity.entity();
    }
    return found;
}

void scene_change_set::restore(bool to_after, const destroy_hook& on_destroy) const
{
    if(registry == nullptr)
    {
        return;
    }
    auto target = [to_after](const recorded_entity_change& change) -> const hpp::optional<recorded_entity_state>&
    {
        return to_after ? change.after : change.before;
    };

    auto entities = find_entities(!to_after);

    // The entities this side has and the registry lacks come back with their ids, so parents and references between
    // them resolve whatever order they load in.
    for(const auto& change : changes)
    {
        if(target(change) && !entities.contains(change.id))
        {
            auto shell = scene::create_entity(*registry, change.name);
            shell.get<id_component>().id = change.id;
            entities[change.id] = shell;
            known_entities[change.id] = shell.entity();
        }
    }

    placed_entities placed;
    std::vector<entt::handle> doomed;
    for(const auto& change : changes)
    {
        const auto it = entities.find(change.id);
        const auto& state = target(change);
        if(!state)
        {
            if(it != entities.end() && it->second.valid())
            {
                doomed.push_back(it->second);
            }
            continue;
        }
        if(it == entities.end() || !it->second.valid())
        {
            continue;
        }
        auto entity = it->second;
        restore_components(entity, *state);
        if(state->has_scripts)
        {
            restore_scripts(entity, *state);
        }
        if(state->has_transform)
        {
            placed.emplace_back(entity, &*state);
        }
    }

    restore_transforms(placed, entities);
    // Before the orders: an entity about to go must not hold a place among the siblings that stay.
    destroy_entities(doomed, on_destroy);
    restore_root_places(placed);
    restore_child_orders(to_after ? orders_after : orders_before, entities);
}

scene_change_recorder::scene_change_recorder(entt::registry& registry) : registry_(&registry)
{
}

scene_change_recorder::~scene_change_recorder()
{
    if(is_recording_)
    {
        stop();
    }
}

auto scene_change_recorder::start() -> bool
{
    auto& observer = get_script_scene_observer();
    if(is_recording_ || observer != nullptr)
    {
        return false;
    }
    reset();
    observer = this;
    is_recording_ = true;
    registry_->on_construct<transform_component>().connect<&scene_change_recorder::on_entity_created>(*this);
    if(check_whole_scene)
    {
        registry_->view<id_component, transform_component>().each(
            [&](entt::entity entity, const id_component& id, const transform_component&)
            {
                if(!id.id.is_nil())
                {
                    whole_scene_before_.emplace(id.id, save_whole(entt::handle(*registry_, entity)));
                }
            });
    }
    return true;
}

auto scene_change_recorder::stop() -> scene_change_set
{
    scene_change_set changes;
    if(!is_recording_)
    {
        return changes;
    }
    registry_->on_construct<transform_component>().disconnect<&scene_change_recorder::on_entity_created>(*this);
    get_script_scene_observer() = nullptr;
    is_recording_ = false;
    changes.registry = registry_;

    for(const auto& recorded : entries_)
    {
        recorded_entity_change change{recorded.id, recorded.name, recorded.before, {}};
        if(!recorded.destroyed)
        {
            const entt::handle entity(*registry_, recorded.entity);
            if(!entity.valid())
            {
                missed_.push_back(fmt::format("Entity '{}' was destroyed without the record seeing it, so undo cannot "
                                              "bring it back.",
                                              recorded.name));
                continue;
            }
            change.after = save_like(entity, recorded.before);
            if(is_same_state(*change.before, *change.after))
            {
                continue;
            }
        }
        changes.known_entities[recorded.id] = recorded.entity;
        changes.changes.push_back(std::move(change));
    }

    for(const auto created : created_)
    {
        const entt::handle entity(*registry_, created);
        auto* id = entity.valid() ? entity.try_get<id_component>() : nullptr;
        if(id == nullptr)
        {
            continue;
        }
        if(id->id.is_nil())
        {
            id->regenerate_id();
        }
        changes.known_entities[id->id] = created;
        changes.changes.push_back({id->id, get_entity_name(entity), {}, save_whole(entity)});
    }
    saved_entity_count_ = entries_.size() + created_.size();
    finish_orders(changes);

    if(check_whole_scene)
    {
        check_missed(changes);
    }
    for(const auto& missed : missed_)
    {
        APPLOG_WARNING("{}", missed);
    }

    entries_.clear();
    entry_of_.clear();
    created_.clear();
    is_created_.clear();
    whole_scene_before_.clear();
    orders_before_.clear();
    is_order_noted_.clear();
    return changes;
}

auto scene_change_recorder::is_recording() const -> bool
{
    return is_recording_;
}

void scene_change_recorder::reach_entity(entt::handle entity)
{
    if(auto* recorded = get_entry(entity))
    {
        note_parent_order(entity);
        complete_whole(entity, recorded->before);
    }
}

void scene_change_recorder::reach_component(entt::handle entity, entt::id_type component_type)
{
    auto* recorded = get_entry(entity);
    if(recorded == nullptr || recorded->before.is_whole)
    {
        return;
    }
    auto& state = recorded->before;
    if(component_type == entt::type_hash<transform_component>::value())
    {
        if(!state.has_transform)
        {
            note_parent_order(entity);
            save_transform(entity, state);
        }
        return;
    }
    if(component_type == entt::type_hash<script_component>::value())
    {
        if(!state.has_scripts)
        {
            save_scripts(entity, state);
        }
        return;
    }
    const auto* kind = find_component_kind(component_type);
    if(kind == nullptr)
    {
        // A component the record does not save on its own: the whole entity is saved instead.
        note_parent_order(entity);
        complete_whole(entity, state);
        return;
    }
    if(state.find_component(component_type) == nullptr)
    {
        save_component(entity, *kind, state);
    }
}

auto scene_change_recorder::get_missed_changes() const -> const std::vector<std::string>&
{
    return missed_;
}

auto scene_change_recorder::get_saved_entity_count() const -> size_t
{
    return saved_entity_count_;
}

void scene_change_recorder::on_component_reached(entt::handle entity, entt::id_type component_type)
{
    reach_component(entity, component_type);
}

void scene_change_recorder::on_entity_reached(entt::handle entity)
{
    reach_entity(entity);
}

auto scene_change_recorder::destroy_entity(entt::handle entity) -> bool
{
    if(!is_recording_ || !is_recorded_registry(entity) || !entity.valid())
    {
        return false;
    }
    std::vector<entt::handle> subtree;
    collect_subtree(entity, subtree);
    for(auto& member : subtree)
    {
        // An entity the record made simply goes: there was none before.
        if(is_created_.erase(member.entity()) > 0)
        {
            created_.erase(std::remove(created_.begin(), created_.end(), member.entity()), created_.end());
            continue;
        }
        if(auto* recorded = get_entry(member))
        {
            note_parent_order(member);
            complete_whole(member, recorded->before);
            recorded->destroyed = true;
            entry_of_.erase(member.entity());
        }
    }
    if(on_destroy)
    {
        on_destroy(entity);
    }
    scene::destroy_entity(entity);
    return true;
}

void scene_change_recorder::on_entity_created(entt::registry& /*registry*/, entt::entity entity)
{
    if(is_created_.insert(entity).second)
    {
        created_.push_back(entity);
    }
}

auto scene_change_recorder::get_entry(entt::handle entity) -> entry*
{
    if(!is_recording_ || !is_recorded_registry(entity) || !entity.valid() || is_created_.contains(entity.entity()))
    {
        return nullptr;
    }
    if(const auto it = entry_of_.find(entity.entity()); it != entry_of_.end())
    {
        return &entries_[it->second];
    }
    const auto id = get_entity_id(entity);
    if(id.is_nil())
    {
        return nullptr;
    }
    entry_of_.emplace(entity.entity(), entries_.size());
    entries_.push_back({entity.entity(), id, get_entity_name(entity), {}, false});
    return &entries_.back();
}

auto scene_change_recorder::is_recorded_registry(entt::handle entity) const -> bool
{
    return entity.registry() == registry_;
}

void scene_change_recorder::check_missed(const scene_change_set& changes)
{
    std::unordered_map<hpp::uuid, const recorded_entity_change*> recorded;
    for(const auto& change : changes.changes)
    {
        recorded.emplace(change.id, &change);
    }
    auto covers = [&](const hpp::uuid& id, auto&& holds) -> bool
    {
        const auto it = recorded.find(id);
        return it != recorded.end() && it->second->before && holds(*it->second->before);
    };

    std::unordered_map<hpp::uuid, recorded_entity_state> after;
    registry_->view<id_component, transform_component>().each(
        [&](entt::entity entity, const id_component& id, const transform_component&)
        {
            if(!id.id.is_nil())
            {
                after.emplace(id.id, save_whole(entt::handle(*registry_, entity)));
            }
        });

    for(const auto& [id, before] : whole_scene_before_)
    {
        const auto name = get_entity_name(find_entity_by_uuid(*registry_, id));
        const auto now = after.find(id);
        if(now == after.end())
        {
            const auto it = recorded.find(id);
            if(it == recorded.end() || it->second->after)
            {
                missed_.emplace_back("An entity was destroyed without the record seeing it, so undo cannot bring it "
                                     "back.");
            }
            continue;
        }
        const auto& state = now->second;
        for(const auto* side : {&before, &state})
        {
            for(const auto& component : side->components)
            {
                const auto* in_before = before.find_component(component.type);
                const auto* in_after = state.find_component(component.type);
                const bool is_same = in_before != nullptr && in_after != nullptr && is_same_component(*in_before, *in_after);
                // Each difference once: from the side before, or from the side after for a component added.
                if(is_same || (side == &state && in_before != nullptr))
                {
                    continue;
                }
                const auto type = component.type;
                if(!covers(id,
                           [type](const recorded_entity_state& held)
                           {
                               return held.is_whole || held.find_component(type) != nullptr;
                           }))
                {
                    missed_.push_back(fmt::format("The {} of entity '{}' changed without the record seeing it.",
                                                  get_component_name(component),
                                                  name));
                }
            }
        }
        const bool is_same_hierarchy = is_same_transform(before.local_transform, state.local_transform) &&
                                       before.active == state.active && before.parent == state.parent;
        if(!is_same_hierarchy && !covers(id,
                                         [](const recorded_entity_state& held)
                                         {
                                             return held.has_transform;
                                         }))
        {
            missed_.push_back(
                fmt::format("The transform or parent of entity '{}' changed without the record seeing it.", name));
        }
        if(!is_same_scripts(before, state) && !covers(id,
                                                      [](const recorded_entity_state& held)
                                                      {
                                                          return held.has_scripts;
                                                      }))
        {
            missed_.push_back(fmt::format("The scripts of entity '{}' changed without the record seeing it.", name));
        }
    }
    for(const auto& [id, state] : after)
    {
        if(whole_scene_before_.contains(id))
        {
            continue;
        }
        const auto it = recorded.find(id);
        if(it == recorded.end() || it->second->before)
        {
            missed_.push_back(fmt::format("Entity '{}' was made without the record seeing it.",
                                          get_entity_name(find_entity_by_uuid(*registry_, id))));
        }
    }
}

void scene_change_recorder::note_parent_order(entt::handle entity)
{
    const auto* transform = entity.try_get<transform_component>();
    const auto parent = transform != nullptr ? transform->get_parent() : entt::handle{};
    if(!parent || is_created_.contains(parent.entity()) || !is_order_noted_.insert(parent.entity()).second)
    {
        return;
    }
    orders_before_.push_back(save_child_order(parent));
}

void scene_change_recorder::finish_orders(scene_change_set& changes) const
{
    std::unordered_set<hpp::uuid> is_ordered;
    for(const auto& before : orders_before_)
    {
        is_ordered.insert(before.parent);
        const entt::handle parent(*registry_, before.parent_entity);
        if(!parent.valid() || get_entity_id(parent) != before.parent)
        {
            // The parent went: it comes back whole, so only its order from before is needed.
            changes.orders_before.push_back(before);
            continue;
        }
        auto after = save_child_order(parent);
        if(after.children != before.children)
        {
            changes.orders_before.push_back(before);
            changes.orders_after.push_back(std::move(after));
        }
    }
    // A parent the code moved children into without reaching its own children: their order as the record left it.
    for(const auto& change : changes.changes)
    {
        if(!change.after || !change.after->has_transform || change.after->parent.is_nil() ||
           !is_ordered.insert(change.after->parent).second)
        {
            continue;
        }
        const entt::handle parent(*registry_, change.after->parent_entity);
        if(parent.valid() && get_entity_id(parent) == change.after->parent)
        {
            changes.orders_after.push_back(save_child_order(parent));
        }
    }
}

void scene_change_recorder::reset()
{
    entries_.clear();
    entry_of_.clear();
    created_.clear();
    is_created_.clear();
    whole_scene_before_.clear();
    orders_before_.clear();
    is_order_noted_.clear();
    missed_.clear();
    saved_entity_count_ = 0;
}

} // namespace unravel
