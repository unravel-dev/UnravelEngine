#pragma once
#include <engine/engine_export.h>

#include <uuid/generate_uuid.h>

#include "prefab.h"
#include "scene_group.h"
#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <engine/assets/asset_handle.h>
#include <entt/entt.hpp>
#include <entt/signal/sigh.hpp>
#include <functional>
#include <hpp/string_view.hpp>
#include <vector>

using namespace entt::literals;

namespace unravel
{
class asset_load;

template<class T>
struct on_load_bus
{
    using sink_t = typename entt::sink<entt::sigh<void(entt::registry&, entt::entity)>>;
    entt::sigh<void(entt::registry&, entt::entity)> sig;
};

template<class T>
inline auto on_load(entt::registry& reg) -> typename on_load_bus<T>::sink_t
{
    auto& ctx = reg.ctx();
    if(!ctx.contains<on_load_bus<T>>())
    {
        return typename on_load_bus<T>::sink_t(ctx.emplace<on_load_bus<T>>().sig);
    }
    return typename on_load_bus<T>::sink_t(ctx.get<on_load_bus<T>>().sig);
}

template<class T>
inline auto on_construct(entt::registry& reg) -> decltype(auto)
{
    return reg.on_construct<T>();
}

template<class T>
inline auto on_update(entt::registry& reg) -> decltype(auto)
{
    return reg.on_update<T>();
}

template<class T>
inline auto on_destroy(entt::registry& reg) -> decltype(auto)
{
    return reg.on_destroy<T>();
}

template<class T>
inline void emit_on_load(entt::registry& reg, entt::entity e)
{
    if (auto* bus = reg.ctx().find<on_load_bus<T>>())
    {
        bus->sig.publish(reg, e);
    }
}

/**
 * @struct on_pre_destroy_bus
 * @brief Announces every entity of a subtree that is about to be destroyed.
 *
 * Published from scene::destroy_entity strictly BEFORE entt::registry::destroy is
 * entered, and before any component is removed. That is the only point where such work
 * can legally happen: registry::destroy removes components in reverse pool-registration
 * order - an accident of which type's storage was assured first - and EnTT documents
 * that adding or removing elements on an entity being destroyed is undefined behaviour.
 *
 * Inside a slot the whole subtree is still intact: every component present, script
 * objects still pinned. Slots may add or remove components, run script code, and
 * destroy other entities, including the one being announced.
 *
 * Two rules for subscribers:
 *   - Mutate your own state BEFORE notifying anyone, so a re-entrant destroy of the
 *     same entity finds no remaining work.
 *   - Be idempotent. A slot that destroys the entity currently being announced causes
 *     a second pass over the same subtree.
 */
struct on_pre_destroy_bus
{
    using sink_t = typename entt::sink<entt::sigh<void(entt::registry&, entt::entity)>>;
    entt::sigh<void(entt::registry&, entt::entity)> sig;
};

inline auto on_pre_destroy(entt::registry& reg) -> typename on_pre_destroy_bus::sink_t
{
    auto& ctx = reg.ctx();
    if(!ctx.contains<on_pre_destroy_bus>())
    {
        return typename on_pre_destroy_bus::sink_t(ctx.emplace<on_pre_destroy_bus>().sig);
    }
    return typename on_pre_destroy_bus::sink_t(ctx.get<on_pre_destroy_bus>().sig);
}


#define ENTT_TAG(name) entt::tag<name##_hs>
/**
 * @struct scene
 * @brief Represents a scene in the ACE framework, managing entities and their relationships.
 */
struct scene
{
    /**
     * @brief Constructs a new scene.
     */
    scene(const std::string& tag_name);

    /**
     * @brief Destroys the scene and cleans up resources.
     */
    ~scene();

    static auto get_all_scenes() -> const std::vector<scene*>&;
    /**
     * @brief Whether @p registry is the registry of a scene that exists, so its entities and components may be
     *        touched. Compared by address, never dereferenced: a handle kept across frames can outlive its scene.
     * @return False for null.
     */
    static auto is_live_registry(const entt::registry* registry) -> bool;
    /**
     * @brief Loads a scene from a prefab asset.
     * @param pfb The asset handle to the scene prefab.
     * @return True if the scene was loaded successfully, false otherwise.
     */
    auto load_from(const asset_handle<scene_prefab>& pfb, bool call_callbacks = true) -> bool;

    /**
     * @brief Reloads the scene from the source prefab asset.
     * @param call_callbacks Whether to call the load callbacks.
     */
    void reload(bool call_callbacks = true);
    /**
     * @brief Unloads the scene, removing all entities.
     */
    void unload();

    /**
     * @brief Removes every entity except the persistent roots and their subtrees.
     *
     * With persistent roots present the rest goes root by root through destroy_entity, so
     * the survivors get the exits of their contacts with what goes, and so does every entity
     * outside any hierarchy that holds a component. What the departing scripts create while
     * they go is removed too. Without persistent roots it is unload().
     */
    void unload_except_persistent();

    /**
     * @brief Reserves the group an additive load tags its roots with. Ids are never reused.
     * @return The reserved group.
     */
    auto reserve_scene_group() -> scene_group_id;

    /**
     * @brief Loads a scene next to the entities already here.
     *
     * Every root created during the load joins `group`, including the roots the loaded
     * scene's own scripts create while it starts. The loaded entities get fresh ids, as a
     * prefab instance does, so the same scene can be loaded twice. A group unloaded already stays
     * empty: nothing loads.
     * @param pfb The scene to load.
     * @param group A group from reserve_scene_group.
     * @param call_callbacks Whether to call the load callbacks.
     * @return True if the scene was loaded.
     */
    auto load_additive(const asset_handle<scene_prefab>& pfb, scene_group_id group, bool call_callbacks = true)
        -> bool;

    /// Whether @p group was unloaded already. Group ids are never reused, so such a group stays empty.
    auto is_unloaded_group(scene_group_id group) const -> bool;

    /**
     * @brief Switches to a prepared scene, as load_from does: the persistent roots stay.
     *
     * A load still preparing is waited for. A failed, cancelled or committed load is refused with the reason
     * logged, and nothing here changes, as is a load of another asset than a scene. A load is committed once; to
     * load a scene again, prepare it again.
     * @param load A load of a scene from asset_loader::prepare.
     * @param call_callbacks Whether to call the load callbacks.
     * @return True if the scene was loaded.
     */
    auto commit(asset_load& load, bool call_callbacks = true) -> bool;

    /**
     * @brief Loads a prepared scene next to the entities already here, as load_additive does.
     *
     * Waits for and refuses loads as commit does. A group unloaded already stays empty: the load is cancelled.
     * @param load A load of a scene from asset_loader::prepare.
     * @param group A group from reserve_scene_group.
     * @param call_callbacks Whether to call the load callbacks.
     * @return True if the scene was loaded.
     */
    auto commit_additive(asset_load& load, scene_group_id group, bool call_callbacks = true) -> bool;

    /**
     * @brief Destroys the roots of a group with their subtrees.
     *
     * Root by root through destroy_entity, so entities of other groups get the exits of their
     * contacts with what goes. Roots the departing scripts create meanwhile join the group and
     * go with it.
     * @param group The group to unload.
     */
    void unload_group(scene_group_id group);

    /**
     * @brief Makes a root entity and its subtree survive load_from and reload.
     * @param entity The entity. It must be a root: a child follows its root.
     * @return False if the entity is invalid or has a parent.
     */
    static auto make_persistent(entt::handle entity) -> bool;

    /**
     * @brief Instantiates a prefab in the scene.
     * @param pfb The asset handle to the prefab.
     * @return A handle to the instantiated entity.
     */
    auto instantiate_out(const asset_handle<prefab>& pfb, entt::handle&, bool call_callbacks = true) -> bool;
    static auto instantiate_out(entt::registry& reg, const asset_handle<prefab>& pfb, entt::handle&, bool call_callbacks = true) -> bool;
    auto instantiate(const asset_handle<prefab>& pfb, bool call_callbacks = true) -> entt::handle;
    auto instantiate(const asset_handle<prefab>& pfb, entt::handle parent, bool call_callbacks = true) -> entt::handle;

    /**
     * @brief Instantiates a prefab and places it before anything learns of it.
     * @param place Called with the root once the prefab is loaded and before the load callbacks run, so the instance's
     *              scripts are created with it already in its place.
     * @return The instance's root; invalid when the prefab did not load.
     */
    static auto instantiate_placed(entt::registry& reg,
                                   const asset_handle<prefab>& pfb,
                                   const std::function<void(entt::handle root)>& place,
                                   bool call_callbacks = true) -> entt::handle;

    void clear_entity(entt::handle& handle);

    /**
     * @brief Destroys an entity and its subtree.
     *
     * The single funnel for entity destruction. Announces the whole subtree on
     * on_pre_destroy - children before parents, with everything still intact - and only
     * then destroys. Safe to call re-entrantly from a slot.
     *
     * Prefer this over entt::handle::destroy anywhere gameplay can observe the entity.
     * A raw destroy skips the announcement, so subsystems holding per-entity state get
     * no chance to settle it while the entity is still readable.
     */
    static void destroy_entity(entt::handle entity);

    /**
     * @struct scoped_destroy_suppression
     * @brief Skips the pre-destroy announcement for bulk teardown.
     *
     * Scene unload, play end and the scratch entities of tools all destroy en masse, where
     * exit callbacks are noise at best and reentrancy hazards at worst. Nested-safe.
     */
    struct scoped_destroy_suppression
    {
        scoped_destroy_suppression();
        ~scoped_destroy_suppression();

        scoped_destroy_suppression(const scoped_destroy_suppression&) = delete;
        scoped_destroy_suppression(scoped_destroy_suppression&&) = delete;
        auto operator=(const scoped_destroy_suppression&) -> scoped_destroy_suppression& = delete;
        auto operator=(scoped_destroy_suppression&&) -> scoped_destroy_suppression& = delete;
    };

    /**
     * @brief Whether a scoped_destroy_suppression is currently active.
     */
    static auto is_destroy_suppressed() -> bool;

    /**
     * @brief Removes an entity's prefab link while keeping its subtree's prefab ids.
     *
     * Removing prefab_component normally *unpacks* the instance: an on_destroy hook strips
     * prefab_id_component down the subtree, because an unlinked entity has no prefab for those
     * ids to mean anything in. That is right for the user's Unlink. It is wrong for the one
     * other reason to drop the link - turning an instantiated prefab into the authoring root
     * of that same prefab - where the ids are the identities the file is keyed by. Regenerating
     * them on the next save makes every instance of the prefab fail to match its own root,
     * rebuild it, and lose whatever was nested under the old one.
     *
     * What the document stated about the nested content is handed to the nested roots as this
     * scene's own statements (re_home_document_statements): the link is gone, and the scene
     * keeps what it sees.
     */
    static void detach_instance_link(entt::handle entity);

    /**
     * @brief Makes what `root`'s document states about its nested content read as `root`'s
     *        own authoring: the document's list is adopted into the root's local list.
     *
     * For the root of a document being edited (prefab mode, the content browser's prefab
     * inspector). Its statements are the author's working set there - editable, revertable -
     * and a save folds them back into the file. Other documents' statements, on the nested
     * roots and above, are not touched.
     */
    static void adopt_document_statements(entt::handle root);

    /**
     * @brief Creates an entity in the scene.
     * @param e The entity identifier.
     * @return A handle to the created entity.
     */
    auto create_handle(entt::entity e) -> entt::handle;

    /**
     * @brief Creates an entity in the scene (const version).
     * @param e The entity identifier.
     * @return A constant handle to the created entity.
     */
    auto create_handle(entt::entity e) const -> entt::const_handle;

    /**
     * @brief Creates an entity in the scene with an optional tag and parent.
     * @param tag The tag for the entity.
     * @param parent The parent entity handle.
     * @return A handle to the created entity.
     */
    auto create_entity(const std::string& tag = {}, entt::handle parent = {}) -> entt::handle;

    /**
     * @brief Clones an existing entity in the scene.
     * @param e The handle to the entity to clone.
     * @param keep_parent Whether to keep the parent relationship.
     * @return A handle to the cloned entity.
     */
    auto clone_entity(entt::handle clone_from, bool keep_parent = true, bool call_callbacks = true) -> entt::handle;
    void clone_entity(entt::handle& clone_to, entt::handle clone_from, bool keep_parent = true, bool call_callbacks = true);

    /**
     * @brief Loads a copy written by save_clone_to_stream into this scene, as clone_entity loads its copy.
     *
     * The copy's roots come back at the scene root, in the order they were written. A reference the copy makes to an
     * entity outside it lands on this scene's entity with that id, or on nothing. Empty, with the reason logged,
     * for a copy this build cannot read.
     */
    auto load_copy(hpp::string_view copy, bool call_callbacks = true) -> std::vector<entt::handle>;

    /**
     * @brief Creates an entity in the specified registry with an optional name and parent.
     * @param r The registry to create the entity in.
     * @param name The name for the entity.
     * @param parent The parent entity handle.
     * @return A handle to the created entity.
     */
    static auto create_entity(entt::registry& r, const std::string& name = {}, entt::handle parent = {}) -> entt::handle;

    /**
     * @brief Clones the entities from one scene to another.
     * @param src_scene The source scene.
     * @param dst_scene The destination scene.
     */
    static void clone_scene(const scene& src_scene, scene& dst_scene, bool call_callbacks = true);

    /**
     * @brief Finds an entity by UUID in the scene.
     * @param uuid The UUID of the entity to find.
     * @return The entity handle if found, otherwise an empty handle.
     */
    static auto find_entity_by_prefab_uuid(entt::handle root_entity, const hpp::uuid& target_uuid) -> entt::handle;

        /**
     * @brief Finds an entity by UUID in the scene.
     * @param uuid The UUID of the entity to find.
     * @return The entity handle if found, otherwise an empty handle.
     */
     auto find_entity_by_uuid(const hpp::uuid& target_uuid) const -> entt::handle;

     /**
      * @brief Gets the scene from an entity handle.
      * @param entity The entity handle.
      * @return The scene if found, otherwise nullptr.
      */
     static auto get_scene(entt::handle entity) -> scene*;


    /**
     * @brief The source prefab asset handle for the scene.
     */
    asset_handle<scene_prefab> source;

    /**
     * @brief The registry that manages all entities in the scene.
     */
    std::unique_ptr<entt::registry> registry{};


    std::string tag{};
};


#define TAG_COMPONENT(name) entt::tag<name##_hs>

/**
 * @brief Finds an entity by id_component UUID in a registry (no scene wrapper required).
 */
ENGINE_EXPORT auto find_entity_by_uuid(entt::registry& registry, const hpp::uuid& target_uuid) -> entt::handle;


} // namespace unravel

namespace entt
{
struct uhandle
{
    uhandle() = default;
    uhandle(entt::handle handle);
    uhandle(entt::registry& registry, const hpp::uuid& uuid) : registry(&registry), uuid(uuid) {}
    uhandle(const uhandle& other) = default;
    uhandle(uhandle&& other) = default;
    auto operator=(const uhandle& other) -> uhandle& = default;
    auto operator=(uhandle&& other) -> uhandle& = default;
    ~uhandle() = default;
    auto resolve() const -> entt::handle;
    auto operator==(const uhandle& other) const -> bool
    {
        return registry == other.registry && uuid == other.uuid;
    }
    auto operator!=(const uhandle& other) const -> bool
    {
        return !(*this == other);
    }
    entt::registry* registry{};
    hpp::uuid uuid{};
};

inline auto make_uhandle(entt::handle handle) -> uhandle
{
    return uhandle(handle);
}

/// The entity of each of @p handles, empty where it is gone. One pass over a registry finds them all, where resolving
/// them one by one walks it once for each.
auto resolve_uhandles(const std::vector<uhandle>& handles) -> std::vector<entt::handle>;
}