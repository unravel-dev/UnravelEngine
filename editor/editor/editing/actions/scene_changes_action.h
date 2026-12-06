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
     * @param step_name The undo step's name.
     * @param recorded What scene_change_recorder::stop returned.
     * @param removals What destroying entities during the record marked on their prefab instances.
     */
    scene_changes_action_t(std::string step_name, scene_change_set recorded, std::vector<prefab_removal_record> removals);

    void do_action() override;
    void undo_action() override;
    auto is_valid() const -> bool override;

private:
    void mark_overrides();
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
