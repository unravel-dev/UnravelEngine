#pragma once

#include <editor/editing/actions/editing_action.h>
#include <engine/ecs/components/prefab_component.h>
#include <engine/meta/ecs/entity.hpp>

#include <entt/entity/handle.hpp>
#include <uuid/generate_uuid.h>

#include <memory>
#include <string>
#include <vector>

namespace unravel
{

/// Whether an instance root sits inside another instance.
auto is_nested_instance(entt::handle entity) -> bool;

/// A removal recorded on one instance: an entity of its prefab (by prefab uid) or a nested
/// instance (by its slot id), stated here or by a document containing the instance.
struct prefab_removal_entry
{
    hpp::uuid id;
    bool is_instance{};
    bool inherited{};
};

/// An entity under an instance that no prefab file of that instance contains.
struct prefab_addition_entry
{
    entt::handle handle;
    bool is_instance{};
    /// Added by the prefab that contains this instance rather than here.
    bool inherited{};
};

/**
 * @brief Everything recorded on one prefab instance: what is stated about its content and by
 *        whom, what was removed from it and what was added under it.
 */
struct prefab_instance_changes
{
    entt::handle root;
    std::string asset_name;
    /// The instance the collection started from, rather than one nested in it.
    bool is_self{};
    statements_about_instance about;
    std::vector<prefab_removal_entry> removals;
    std::vector<prefab_addition_entry> additions;
    size_t local_count{};
    size_t inherited_count{};
    size_t added_count{};
};

/**
 * @brief The root (when it is an instance) plus every instance nested below it, each with its
 *        changes, in hierarchy order.
 *
 * The first entry is always the root's own. An authoring root - the content of the prefab being
 * edited - is not an instance: its entry only collects direct additions.
 */
auto collect_prefab_changes(entt::handle root) -> std::vector<prefab_instance_changes>;

/**
 * @brief Drops everything stated here on one instance, so its next sync puts it back to exactly
 *        what the prefabs say. What a containing document states stays; added entities stay.
 */
void revert_local_changes(prefab_component& prefab_comp);

/**
 * @brief Why an instance cannot be written into its prefab file, in full sentences, or empty when it can.
 *
 * Refused for a prefab this build does not load (find_document_problem): the instance holds only this scene's copy
 * of it, and writing that would replace what a newer engine wrote.
 */
auto find_apply_problem(entt::handle root) -> std::string;

/**
 * @brief Writes an instance into its prefab file and re-homes what it carried: what was stated
 *        here about the nested content is the document's statement now, what was stated about
 *        this instance's own content is its content.
 *
 * One override survives - a nested root's own placement, which is the containing document's to
 * state; dropping it would let the container's next replay snap the instance back to where it
 * was before the move. Does not sync; the caller does (editing_manager::sync_after_override_change).
 *
 * @param error When set, receives why nothing was written: find_apply_problem's reason, or a failed write.
 * @return False when nothing was written; the instance is then as it was.
 */
auto apply_instance_to_prefab(entt::handle root, std::string* error = nullptr) -> bool;

/**
 * @brief Why an entity cannot be unlinked from its prefab, in a full sentence, or empty when it can.
 *
 * Only an instance's root unlinks, and only where the instance was placed: content the prefab supplies - an entity
 * inside, an instance nested in it - would come back beside the unlinked one at the next sync.
 */
auto find_unlink_problem(entt::handle entity) -> std::string;

/**
 * @brief Makes the undoable action that unlinks instances from their prefabs: each stays, with every value it has
 *        now, as plain entities. Undo rebuilds the instances as they were, with what was recorded on them.
 *
 * @param roots Instance roots find_unlink_problem has no objection to.
 */
auto make_unlink_action(const std::vector<entt::handle>& roots) -> std::shared_ptr<editing_action_t>;

} // namespace unravel
