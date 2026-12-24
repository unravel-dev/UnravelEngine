#pragma once

#include "editing_action.h"

#include <editor/editing/prefab_removal_record.h>
#include <engine/scripting/scene_change_recorder.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace unravel
{

class scene;

/**
 * @brief One undo step for what code changed in a scene while a scene_change_recorder watched it.
 *
 * The changes are made when the step is made: its first do only records what they mean for prefab instances, as the
 * Inspector's own edits do. Undo puts every changed entity back as it was, the destroyed ones with their ids, and
 * destroys the ones the code made; redo puts the code's result back. Its memory is the before and after states of what
 * changed.
 */
struct scene_changes_action_t : crtp_meta_type<scene_changes_action_t, editing_action_t>
{
    /// What an override recorded: one of the two records, in the order the step recorded them.
    struct marked_override
    {
        bool is_reparent{};
        prefab_override_record overrides{};
        prefab_reparent_record reparent{};
    };

    scene_change_set changes{};
    /// What destroying entities recorded on the prefab instances that contained them.
    std::vector<prefab_removal_record> removal_records{};
    /// What the changes recorded in the instances' override lists.
    std::vector<marked_override> marked_overrides{};
    /// The changes are live when the step is made; only a redo puts them back.
    bool is_edit_live{true};
    /**
     * @brief Merges the step with the step before it when that one merges too, has the same name and changed the same
     *        registry, and neither made, destroyed or reordered entities: the frames of one drag in a custom editor
     *        become one step. Set before the step is done.
     */
    bool merges_with_same_name{};

    /**
     * @param step_name The undo step's name.
     * @param recorded What scene_change_recorder::stop returned.
     * @param removals What destroying entities during the record marked on their prefab instances.
     */
    scene_changes_action_t(std::string step_name, scene_change_set recorded, std::vector<prefab_removal_record> removals);

    void do_action() override;
    void undo_action() override;
    auto is_valid() const -> bool override;
    auto is_mergeable(const editing_action_t& previous) const -> bool override;
    /// Keeps the earlier step's states from before it and its override records ahead of this step's.
    void merge_with(const editing_action_t& previous) override;

private:
    void mark_overrides();
    /// Whether the step only changed entities that existed before and after it, in the same order.
    auto changes_values_only() const -> bool;
};

/// What record_scene_changes saw.
struct scene_changes_record
{
    /// False when another record was running: the code did not run.
    bool is_recorded{};
    /// The undo step, or null when nothing changed. Not on the undo stack yet: hand it to editing_manager::do_action.
    std::shared_ptr<scene_changes_action_t> action{};
    /// Changes the record could not put back, one sentence each. Filled only by the whole-scene check.
    std::vector<std::string> missed{};
    /// How many entities the record saved: those the code reached and those it made.
    size_t saved_entity_count{};
};

/**
 * @brief A record of what code changes in a scene, which its owner starts and finishes: the code runs between the two,
 *        in any number of calls. A custom editor's button records from its click until its editor returns.
 *
 * It is the script scene observer while it records, so it lives where it was made until it is finished.
 */
class scene_changes_recording
{
public:
    /**
     * @brief Starts recording @p target_scene for the undo step @p name. is_recording() is false when another record
     *        runs: nothing is recorded then.
     * @param check_whole_scene Saves every entity before and after, to list what the record missed.
     */
    scene_changes_recording(scene& target_scene, std::string name, bool check_whole_scene = false);
    /// Finishes a record that is still running and drops its undo step: what changed stays changed.
    ~scene_changes_recording();
    scene_changes_recording(const scene_changes_recording&) = delete;
    auto operator=(const scene_changes_recording&) -> scene_changes_recording& = delete;

    auto is_recording() const -> bool;
    /// Saves @p targets whole, as code reaching them would.
    void reach(const std::vector<entt::handle>& targets);
    /// Saves the scripts of @p targets alone, for code that writes their values.
    void reach_scripts(const std::vector<entt::handle>& targets);
    /// The undo step's name.
    auto get_name() const -> const std::string&;
    /// Stops recording and returns what changed; an entity removal marked on an instance is put back when nothing did.
    auto finish() -> scene_changes_record;

private:
    std::string name_;
    std::vector<prefab_removal_record> removals_;
    std::unique_ptr<scene_change_recorder> recorder_;
};

/**
 * @brief Runs @p run while recording what it changes in @p target_scene, as one undo step named @p name.
 *
 * @p targets are saved whole before the run, as code reaching them would. An entity the code destroys leaves the
 * selection and is recorded as removed on its prefab instance, as a delete is. The cost follows what the code reaches;
 * @p check_whole_scene saves every entity before and after the run to list what the record missed.
 */
auto record_scene_changes(scene& target_scene,
                          const std::string& name,
                          const std::vector<entt::handle>& targets,
                          const std::function<void()>& run,
                          bool check_whole_scene = false) -> scene_changes_record;

} // namespace unravel
