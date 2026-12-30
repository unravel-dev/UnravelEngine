#pragma once

#include <engine/ecs/scene_group.h>
#include <engine/scripting/script_scene_observer.h>

#include <entt/entity/registry.hpp>
#include <entt/meta/meta.hpp>
#include <hpp/optional.hpp>
#include <math/math.h>
#include <uuid/generate_uuid.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace unravel
{

/// One component of an entity in a record, saved in the form prefab overrides compare.
struct recorded_component
{
    /// The component's entt::type_hash.
    entt::id_type type{};
    /// The component's reflected type.
    entt::meta_type meta;
    /// The saved component; empty when the entity does not have it.
    std::string state;
};

/// One script of an entity in a record, as the per-script save wrote it.
struct recorded_script
{
    hpp::uuid slot;
    /// The full name of the script's type.
    std::string type_name;
    std::string state;
};

/**
 * @brief What a record holds of one entity: the parts code reached, or the whole entity.
 *
 * The whole entity is every saved component, its transform with its place in the hierarchy, and its scripts: put
 * back, the entity has these components and scripts and no others. A partial state holds the components code reached,
 * the transform and the place when code reached the transform, and the scripts when code reached them.
 */
struct recorded_entity_state
{
    bool is_whole{};
    /// Saved components other than the id, the transform and the scripts.
    std::vector<recorded_component> components;

    bool has_transform{};
    math::transform local_transform;
    bool active{true};
    /// The parent's id; nil at the root of the registry.
    hpp::uuid parent;
    /// The parent when the state was saved, to find it again without a search; checked against the id before use.
    entt::entity parent_entity{entt::null};
    /// At the root, the order among the roots of the registry. A child's place among its siblings is kept in its
    /// parent's recorded_child_order instead: a sibling index changes when an earlier sibling leaves.
    uint64_t place{};
    /// At the root, the loaded scene the entity and its subtree belong to.
    scene_group_id group{MAIN_SCENE_GROUP};

    bool has_scripts{};
    bool has_script_component{};
    /// The script component as a whole, in the form prefab overrides compare; empty without one.
    std::string scripts_state;
    std::vector<recorded_script> scripts;

    /// The saved component of @p type, or null when the state does not hold that type.
    auto find_component(entt::id_type type) const -> const recorded_component*;
    /// Takes over the parts of @p other, a state of the same entity, that this one does not hold.
    void add_missing_parts(const recorded_entity_state& other);
};

/// The order of one parent's children, by id.
struct recorded_child_order
{
    hpp::uuid parent;
    /// The parent when the order was saved, to find it again without a search; checked against the id before use.
    entt::entity parent_entity{entt::null};
    std::vector<hpp::uuid> children;
};

/// What a record changed of one entity: its state before and after; none when it did not exist then.
struct recorded_entity_change
{
    hpp::uuid id;
    /// The entity's name, for messages.
    std::string name;
    hpp::optional<recorded_entity_state> before;
    hpp::optional<recorded_entity_state> after;
};

/**
 * @brief What code changed in a registry while a scene_change_recorder watched it, and what puts either side back.
 *
 * Each entity is put back on its own, by its id, in four passes: the entities the side has and the registry lacks
 * come back with their ids, every entity takes its values and parent, the entities the side does not have are
 * destroyed, and last the roots take their order and each recorded parent the order of its children. So any mix of
 * made, moved and destroyed entities comes back, whatever order the code worked in.
 */
struct scene_change_set
{
    /// Called with the top of each subtree a restore is about to destroy, while it is still whole.
    using destroy_hook = std::function<void(entt::handle)>;

    entt::registry* registry{};
    std::vector<recorded_entity_change> changes;
    /// Where each entity of the changes was last seen, to find it again without a search; checked against its id
    /// before use, and kept current by the restores.
    mutable std::unordered_map<hpp::uuid, entt::entity> known_entities;
    /// The order of the children of each parent whose children the code reached, as it was before the record and as
    /// the record left it; only those that differ.
    std::vector<recorded_child_order> orders_before;
    std::vector<recorded_child_order> orders_after;

    auto empty() const -> bool;
    /// Entities the record made, destroyed, and changed.
    auto count_created() const -> size_t;
    auto count_destroyed() const -> size_t;
    auto count_changed() const -> size_t;

    /// Puts the changed entities back as they were before the record.
    void restore_before(const destroy_hook& on_destroy = {}) const;
    /// Puts the changed entities back as the record left them.
    void restore_after(const destroy_hook& on_destroy = {}) const;

    /**
     * @brief Takes in @p earlier, the changes the record just before this one made: each entity then goes back to its
     *        state before the earlier record and forward to its state after this one. Neither may have made, destroyed
     *        or reordered entities.
     */
    void merge_earlier(const scene_change_set& earlier);

    /**
     * @brief The entities of the registry with the ids of the changes and of their parents.
     *
     * Each is found where it was last seen; only ids found nowhere cost one pass over the registry, so the cost follows
     * the number of changes, not the size of the scene.
     * @param is_at_after Whether the registry holds the side after the record: the entities that side lacks are not
     *        looked for.
     */
    auto find_entities(bool is_at_after) const -> std::unordered_map<hpp::uuid, entt::handle>;

private:
    void restore(bool to_after, const destroy_hook& on_destroy) const;
};

/**
 * @brief Records what code changes in one registry, saving only what the code reaches.
 *
 * While it runs it is the script scene observer: the bindings report each entity and component before they touch
 * it, and the record saves each the first time (a component alone, or the whole entity when code reaches the entity
 * itself). An entity code destroys is saved whole, with its subtree, before the record destroys it; an entity made
 * while it runs is noticed through the registry and saved once at the end. stop() saves again only what was reached
 * and keeps what differs. The cost follows what the code reaches, never the size of the scene.
 *
 * It cannot see a write that reaches no binding: a C# object kept from an earlier call, or a scene changed by other
 * code during the record. check_whole_scene finds such changes by saving every entity before and after.
 */
class scene_change_recorder final : public script_scene_observer
{
public:
    explicit scene_change_recorder(entt::registry& registry);
    ~scene_change_recorder() override;

    scene_change_recorder(const scene_change_recorder&) = delete;
    auto operator=(const scene_change_recorder&) -> scene_change_recorder& = delete;

    /// Called with an entity the recorded code destroys, the top of its subtree, before the record destroys it.
    scene_change_set::destroy_hook on_destroy;
    /// A developer check: every entity is saved when the record starts and when it stops, and what changed outside
    /// the record is listed by get_missed_changes. Its cost follows the size of the scene. Set before start().
    bool check_whole_scene{};

    /**
     * @brief Starts recording: installs the recorder as the script scene observer and watches the registry for new
     *        entities.
     * @return False when another observer records already; nothing is recorded then.
     */
    auto start() -> bool;
    /// Stops recording and returns what changed; empty when nothing did.
    auto stop() -> scene_change_set;
    auto is_recording() const -> bool;

    /// Saves @p entity whole, as code reaching it would: the targets of a command, before it runs.
    void reach_entity(entt::handle entity);
    /// Saves the component of @p entity whose entt::type_hash is @p component_type, as a binding reaching it would.
    void reach_component(entt::handle entity, entt::id_type component_type);

    /// What changed that the last record could not put back, one sentence each.
    auto get_missed_changes() const -> const std::vector<std::string>&;
    /// How many entities the last record saved: those code reached and those it made.
    auto get_saved_entity_count() const -> size_t;

    void on_component_reached(entt::handle entity, entt::id_type component_type) override;
    void on_entity_reached(entt::handle entity) override;
    auto destroy_entity(entt::handle entity) -> bool override;

private:
    /// An entity that existed when the record started, as it was when code first reached it.
    struct entry
    {
        entt::entity entity{entt::null};
        hpp::uuid id;
        std::string name;
        recorded_entity_state before;
        bool destroyed{};
    };

    void on_entity_created(entt::registry& registry, entt::entity entity);
    /// The entry of @p entity, made on first use; null for an entity the record made.
    auto get_entry(entt::handle entity) -> entry*;
    auto is_recorded_registry(entt::handle entity) const -> bool;
    void check_missed(const scene_change_set& changes);
    /// Saves the order of @p entity's parent's children the first time a child of it is reached: nothing changes that
    /// order without reaching one of them first, so it is the order from before the record.
    void note_parent_order(entt::handle entity);
    /// Puts in @p changes the orders as the record leaves them, and drops those that did not change.
    void finish_orders(scene_change_set& changes) const;
    void reset();

    entt::registry* registry_{};
    bool is_recording_{};
    std::vector<entry> entries_;
    std::unordered_map<entt::entity, size_t> entry_of_;
    /// Entities made while recording, in the order they were made.
    std::vector<entt::entity> created_;
    std::unordered_set<entt::entity> is_created_;
    /// Every entity when the record started, for check_whole_scene.
    std::unordered_map<hpp::uuid, recorded_entity_state> whole_scene_before_;
    std::vector<recorded_child_order> orders_before_;
    std::unordered_set<entt::entity> is_order_noted_;
    std::vector<std::string> missed_;
    size_t saved_entity_count_{};
};

} // namespace unravel
