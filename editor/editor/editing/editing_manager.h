#pragma once
#include "editor_actions.h"
#include "gizmo_settings.h"
#include "view_setup.h"
#include "uuid/generate_uuid.h"

#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <engine/frame_times.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <math/math.h>
#include <uuid/generate_uuid.h>

#include <editor/imgui/integration/imgui.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspectors.h>
#include "actions/undo_redo_stack.h"
#include "actions/actions.h"

namespace unravel
{

struct editing_manager
{
    undo_redo_stack undo_stack;
    std::vector<std::shared_ptr<editing_action_t>> pending_actions; // Actions waiting to be executed
    class undo_group;
    /// The undo step the actions done now go into; null while each is a step of its own.
    undo_group* open_undo_group{};
    std::stack<bool> undo_stack_enabled;

    struct selection
    {
        std::vector<entt::meta_any> objects{entt::meta_any{}};
        /// Where a range starts (select_range): the object a click without Shift selected last.
        entt::meta_any anchor;
    };

    struct focused
    {
        entt::meta_any object;
        delta_t remaining_time{};

        /// A file or folder for the content browser to show: it opens the folder holding it and
        /// scrolls to it. Cleared once the content browser takes it.
        fs::path focus_path{};
    };

    struct inverse_kinematics
    {
        int num_nodes = 2;
    };

    enum select_mode
    {
        normal,
        ctrl,
        shift,
    };

    enum class editing_mode
    {
        scene,
        prefab
    };
    
    enum class save_option
    {
        yes,    // Save changes
        no,     // Don't save changes
        prompt  // Prompt the user whether to save changes
    };

    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    void on_play_before_begin(rtti::context& ctx);
    void on_play_begin(rtti::context& ctx);
    void on_play_after_end(rtti::context& ctx);
    /// The engine reports the graphics device lost: the editor asks what to do with the unsaved work
    /// (editor_actions::recover_from_lost_device).
    void on_graphics_device_lost(rtti::context& ctx);
    void on_frame_update(rtti::context& ctx, const frame_times& times);
    /**
     * @brief Runs the scripts' editor hooks of the frame: OnValidate of the scripts whose values were loaded, then
     * the gizmo hooks (draw_script_gizmos).
     */
    void on_frame_run_script_hooks(rtti::context& ctx, const frame_times& times);
    /**
     * @brief Calls the scripts' gizmo hooks on the edited scene (the open prefab's, or the game's), as the Gizmos
     * menu's Scripts row asks, while a view shows gizmos: the Scene view with its gizmos on or the Game view with its
     * Gizmos toggle on.
     */
    void draw_script_gizmos(rtti::context& ctx);
    void on_script_recompile(rtti::context& ctx, const std::string& protocol, uint64_t version);
    void on_prefab_updated(const asset_handle<prefab>& pfb);

    /**
     * @brief Rewrites the loaded prefabs nesting `changed`, at any depth, whose statements went
     *        stale with the change - a removal of a component the nested asset no longer has.
     *
     * A replay drops such a statement from the copy it reads, but the file keeps it, and it would
     * hide the component if the nested asset gained it again. Each candidate is loaded the way
     * prefab mode loads it and written back only when its load dropped something. The prefab open
     * in prefab mode is left to its own save; its live copy is pruned by the same replays.
     */
    void prune_stale_statements_in_dependents(rtti::context& ctx, const asset_handle<prefab>& changed);

    void sync_prefab_entity(rtti::context& ctx, entt::handle entity, const asset_handle<prefab>& pfb);

    /**
     * @brief The sync to run after overrides were reverted or restored under an entity.
     *
     * For an entity at or inside an instance: the outermost instance, whose replay owns the
     * values being reverted to and cascades into everything nested. When that outermost
     * instance is an authoring root - the prefab being edited, which is upstream of its own
     * file - it is not replayed; the instances directly under it are synced against their own
     * prefabs instead, which is what restores a reverted value from the prefab that owns it.
     */
    void sync_after_override_change(rtti::context& ctx, entt::handle entity);
    void sync_prefab_instances(rtti::context& ctx, scene* scn);
    auto get_select_mode() const -> select_mode;

    //-----------------------------------------------------------------------------
    //  Name : select ()
    /// <summary>
    /// Selects an object. Can be anything.
    /// </summary>
    //-----------------------------------------------------------------------------
    void focus(entt::meta_any object);
    void focus_path(const fs::path& object);

    template<typename T>
    void foucs_asset(const asset_handle<T>& entry)
    {
        focus(entry);
        focus_path(fs::resolve_protocol(entry.id()));
    }

    //-----------------------------------------------------------------------------
    //  Name : unselect ()
    /// <summary>
    /// Clears the selection data.
    /// </summary>
    //-----------------------------------------------------------------------------
    void unselect(bool clear_selection_tools = true);
    void unfocus();

    //-----------------------------------------------------------------------------
    //  Name : try_unselect ()
    /// <summary>
    /// Clears the selection data if it maches the type.
    /// </summary>
    //-----------------------------------------------------------------------------
    template<typename T>
    void try_unselect()
    {
        if(is_selected_type<T>())
        {
            unselect();
        }
    }

    template<typename T>
    void try_unfocus()
    {
        if(focused_data.object.type() == entt::resolve<T>())
        {
            unfocus();
        }
    }

    template<typename T>
    auto is_selected(const T& entry) -> bool
    {
        for(const auto& object : selection_data.objects)
        {
            if(is_selected_impl(entry, object))
            {
                return true;
            }
        }
        return false;
    }

    template<typename T>
    auto is_selected_type() -> bool
    {
        const auto& selected = get_active_selection();

        return selected && selected.type() == entt::resolve<T>();
    }

    auto get_active_selection() const -> const entt::meta_any&
    {
        return selection_data.objects.back();
    }

    auto get_active_selection() -> entt::meta_any&
    {
        return selection_data.objects.back();
    }

    auto get_selections() const -> hpp::span<const entt::meta_any>
    {
        return selection_data.objects;
    }

    auto get_selections() -> hpp::span<entt::meta_any>
    {
        return selection_data.objects;
    }

    template<typename T>
    auto get_active_selection_as() const -> const T&
    {
        return get_active_selection().cast<const T&>();
    }

    template<typename T>
    auto try_get_active_selection_as() -> T*
    {
        auto& active = get_active_selection();
        if(active.type() == entt::resolve<T>())
        {
            return &active.cast<T&>();
        }

        return nullptr;
    }

    template<typename T>
    auto try_get_active_selection_as() const -> const T*
    {
        const auto& active = get_active_selection();
        if(active.type() == entt::resolve<T>())
        {
            return &active.cast<T&>();
        }

        return nullptr;
    }

    template<typename T>
    auto try_get_selections_as() const -> std::vector<const T*>
    {
        std::vector<T*> result;

        for(const auto& obj : selection_data.objects)
        {
            if(obj.type() == entt::resolve<T>())
            {
                result.emplace_back(&obj.cast<T&>());
            }
        }

        return result;
    }

    template<typename T>
    auto try_get_selections_as() -> std::vector<T*>
    {
        std::vector<T*> result;

        for(auto& obj : selection_data.objects)
        {
            if(obj.type() == entt::resolve<T>())
            {
                result.emplace_back(&obj.cast<T&>());
            }
        }

        return result;
    }

    template<typename T>
    auto try_get_selections_as_copy() const -> std::vector<T>
    {
        std::vector<T> result;

        for(const auto& obj : selection_data.objects)
        {
            if(obj.type() == entt::resolve<T>())
            {
                result.emplace_back(obj.cast<T>());
            }
        }

        return result;
    }

    template<typename T>
    auto is_focused(const T& entry) -> bool
    {
        const auto& focused = focused_data.object;

        if(focused.type() != entt::resolve<T>())
        {
            return false;
        }

        return focused.cast<T>() == entry;
    }

    template<typename T>
    auto is_focused(const asset_handle<T>& entry) -> bool
    {
        const auto& focused = focused_data.object;

        if(focused.type() == entt::resolve<asset_handle<T>>())
        {
            return focused.cast<asset_handle<T>>() == entry;
        }

        if(focused.type() != entt::resolve<fs::path>())
        {
            return false;
        }

        return focused.cast<fs::path>() == fs::resolve_protocol(entry.id());
    }

    template<typename T>
    auto try_get_active_focus_as() const -> const T*
    {
        const auto& focused = focused_data.object;
        if(focused.type() == entt::resolve<T>())
        {
            return focused.try_cast<T>();
        }

        return nullptr;
    }

    template<typename T>
    void unselect(const T& entry)
    {
        const std::vector<entt::meta_any> old_selection = selection_data.objects;
        unselect_impl(entry);
        queue_selection_step("Unselect", old_selection, false);
    }

    /**
     * @brief Selects entities, assets, folders and files as one step; the last one becomes the active one.
     * @param objects Entity handles, asset handles or paths, as the panels select them.
     * @param is_added Whether they join what is selected instead of replacing it.
     */
    void select_objects(const std::vector<entt::meta_any>& objects, const std::string& hint, bool is_added = false);

    /**
     * @brief Selects a range of a list as Shift+click does: from the object selected last without Shift, or the active
     *        one when that is not selected any more, to @p clicked, both included. @p clicked alone when the list does
     *        not show where the range starts.
     * @param shown What the list shows, in its order.
     * @param is_added Whether the range joins what is selected instead of replacing it.
     */
    void select_range(const std::vector<entt::meta_any>& shown, const entt::meta_any& clicked, bool is_added = false);

    /// Takes every selected object @p is_left_out accepts out of the selection, as one step.
    template<typename Predicate>
    void unselect_if(const Predicate& is_left_out)
    {
        const std::vector<entt::meta_any> old_selection = selection_data.objects;
        std::erase_if(selection_data.objects, is_left_out);
        sanity_check_selection_data();
        queue_selection_step("Unselect", old_selection, false);
    }

    /// Selects entities as part of the action that runs, such as the one that makes them: a selection step of its own
    /// would make the first undo take back that alone.
    void select_within_step(const std::vector<entt::handle>& entities);

    template<typename T>
    void select(const T& entry, select_mode mode = select_mode::normal, std::string hint = "")
    {
        if(hint.empty())
        {
            if constexpr(std::is_same_v<T, entt::handle>)
            {
                
                if(auto tag = entry.template try_get<tag_component>())
                {
                    hint = tag->name + " (Entity)";
                }
                else
                {
                    hint = "Entity";
                }
            }
        }
        const std::vector<entt::meta_any> old_selection = selection_data.objects;
        select_impl(entry, mode);
        queue_selection_step("Select " + hint, old_selection, true);

        // auto& ctx = engine::context();
        // auto& ui_ev = ctx.get_cached<ui_events>();
        // ui_ev.on_selection_changed();
    }

    // Unified action system - all actions go through this interface
    // Whether an action is undoable depends on the action's is_undoable() method
    //
    // Usage examples:
    // 1. Non-undoable action: do_action("Quick Fix", []() { /* do something */ });
    // 2. Undoable action: do_action("Move", []() { move(); }, []() { restore(); });
    // 3. Custom action: do_action<transform_move_action_t>("Move Entity", entity, old_pos, new_pos);
    // 4. Manual undo/redo: undo(), redo(), can_undo(), can_redo()
    
    // Add an action with a lambda/function (non-undoable)
    void do_action(const std::string& name, const std::function<void()>& action);
    
    // Add an action with both do and undo lambdas (undoable)
    void do_action(const std::string& name, const std::function<void()>& do_action, const std::function<void()>& undo_action);
    
    // Add any action object (undoable or non-undoable determined by action itself)
    void do_action(const std::string& name, std::shared_ptr<editing_action_t> action);
    
    template<typename ActionType, typename... Args>
    void do_action(const std::string& name, Args&&... args)
    {
        auto action = std::make_shared<ActionType>(std::forward<Args>(args)...);
        do_action(name, std::move(action));
    }

    void queue_action(const std::string& name, const std::function<void()>& action);
    
    // Add an action with both do and undo lambdas (undoable)
    void queue_action(const std::string& name, const std::function<void()>& do_action, const std::function<void()>& undo_action);
    
    // Add any action object (undoable or non-undoable determined by action itself)
    void queue_action(const std::string& name, std::shared_ptr<editing_action_t> action);
    
    template<typename ActionType, typename... Args>
    void queue_action(const std::string& name, Args&&... args)
    {
        auto action = std::make_shared<ActionType>(std::forward<Args>(args)...);
        queue_action(name, std::move(action));
    }

    void add_action(const std::string& name, std::shared_ptr<editing_action_t> action, bool immediate = true);


    void push_undo_stack_enabled(bool enabled);
    void pop_undo_stack_enabled();

    /**
     * @brief Records the actions done while it lives as undo steps (push_undo_stack_enabled(true)), and restores what
     * was in force when it ends. With no manager it does nothing, for callers that may run without one.
     */
    class undo_scope
    {
    public:
        explicit undo_scope(editing_manager* manager) : em_(manager)
        {
            if(em_ != nullptr)
            {
                em_->push_undo_stack_enabled(true);
            }
        }
        ~undo_scope()
        {
            if(em_ != nullptr)
            {
                em_->pop_undo_stack_enabled();
            }
        }
        undo_scope(const undo_scope&) = delete;
        auto operator=(const undo_scope&) -> undo_scope& = delete;

    private:
        editing_manager* em_{};
    };

    /**
     * @brief Makes one undo step, named after the first, of the actions done while it lives. With no manager it does
     * nothing, for callers that group only at times.
     */
    class undo_group
    {
    public:
        explicit undo_group(editing_manager* manager);
        ~undo_group();
        undo_group(const undo_group&) = delete;
        auto operator=(const undo_group&) -> undo_group& = delete;

    private:
        friend struct editing_manager;
        editing_manager* em_{};
        undo_group* outer_{};
        std::vector<std::shared_ptr<editing_action_t>> steps_;
    };
    
    // Execute all pending actions (called automatically each frame)
    void execute_actions();
    /// Executes one action now: runs it, notifies, and moves it to the undo stack if undoable.
    void execute_action(std::shared_ptr<editing_action_t>& action);
    /// Gives @p action, which ran, to the undo group being made, or to the undo stack without one.
    void add_undo_step(std::shared_ptr<editing_action_t> action);
    /// Rebuilds the armatures the just-executed @p action left pending (a mesh change) and
    /// replaces @p action with one undo step holding it and the node changes.
    void fold_armature_rebuilds(std::shared_ptr<editing_action_t>& action);

    // Undo/Redo operations
    auto undo() -> std::shared_ptr<editing_action_t>;
    auto redo() -> std::shared_ptr<editing_action_t>;
    auto can_undo() const -> bool { return undo_stack.can_undo(); }
    auto can_redo() const -> bool { return undo_stack.can_redo(); }
    

    // Pending actions management
    auto has_pending_actions() const -> bool { return !pending_actions.empty(); }
    auto get_pending_actions_count() const -> size_t { return pending_actions.size(); }
    
    /// Whether the open scene has changes that are not saved. An edit of the prefab open in prefab mode is not one
    /// (has_unsaved_prefab_changes).
    auto has_unsaved_changes() const -> bool { return has_unsaved_changes_; }
    void clear_unsaved_changes() { has_unsaved_changes_ = false; }
    /// Marks the scene as changed with no undo step: for a value derived from it, such as a navigation bake key.
    void mark_unsaved_changes() { has_unsaved_changes_ = true; }
    /// Rises with every action that changes scene content, every undo and redo, in edit mode and in play, and when the
    /// scene is opened or closed (clear).
    auto get_edit_revision() const -> uint64_t { return edit_revision_; }

    /// Starts a new undo step: the next action never merges into the previous one. For edits made outside a
    /// mouse gesture (MCP tool calls), where the per-gesture merge boundary never comes.
    void break_undo_merge();
    /// Whether anything was edited in prefab mode since it was entered or last saved.
    auto has_unsaved_prefab_changes() const -> bool { return prefab_has_unsaved_changes_; }
    /// Whether the open scene, or the prefab open in prefab mode, has changes that are not saved.
    auto has_unsaved_work() const -> bool
    {
        return has_unsaved_changes_ || (is_prefab_mode() && prefab_has_unsaved_changes_);
    }

    void clear(bool clear_unsaved = true);

    // Prefab editing mode methods
    void enter_prefab_mode(rtti::context& ctx, const asset_handle<prefab>& prefab, bool auto_save = false);
    void exit_prefab_mode(rtti::context& ctx, save_option save_changes = save_option::prompt);
    auto is_prefab_mode() const -> bool { return current_mode == editing_mode::prefab; }
    /// Writes the prefab open in prefab mode. False, with an error logged and shown, when its root is gone or the
    /// file could not be written; the edits then stay unsaved.
    auto save_prefab_changes(rtti::context& ctx) -> bool;
    
    // Returns the active scene based on the current edit mode
    auto get_active_scene(rtti::context& ctx) -> scene*;

    /// The icons and gizmos the Scene view shows now.
    auto get_gizmo_setup() const -> gizmo_setup
    {
        return {show_gizmos, billboard_data, gizmos};
    }

    /// Makes the Scene view show these icons and gizmos.
    void apply_gizmo_setup(const gizmo_setup& setup)
    {
        show_gizmos = setup.show_gizmos;
        billboard_data = setup.billboards;
        gizmos = setup.selection;
    }

    /// The tools of the Scene view's toolbar as they are set now.
    auto get_view_tools() const -> view_tools
    {
        return {operation, mode, snap_data};
    }

    void apply_view_tools(const view_tools& tools)
    {
        operation = tools.operation;
        mode = tools.mode;
        snap_data = tools.snap;
    }

    void unload_scenes_scripting(const std::vector<scene*>& scenes);

    void on_action_executed(std::shared_ptr<editing_action_t> action);

    /// Marks what @p action edited, the scene or the open prefab, as changed: run, undone or redone.
    void mark_changed_by(const editing_action_t& action);

    /// Every icon and gizmo of the Scene view: the master switch over billboard_data and gizmos. The transform
    /// handles and the grid have controls of their own.
    bool show_gizmos = true;
    /// The Game view draws the shapes and labels scripts draw (Gizmos.Draw*); its toolbar's Gizmos toggle.
    bool show_game_view_gizmos = true;
    /// enable wireframe selection
    bool wireframe_selection = true;
    /// Automatically flag reflection probes dirty whenever the scene is modified (while not playing).
    /// Edits to static geometry cause probes to rebuild in the background.
    bool auto_rebuild_reflection_probes = true;
    /// current manipulation gizmo operation.
    ImGuizmo::OPERATION operation = ImGuizmo::TRANSLATE;
    /// current manipulation gizmo space.
    ImGuizmo::MODE mode = ImGuizmo::LOCAL;
    /// selection data containing selected object
    selection selection_data;

    focused focused_data;

    /// snap data containging various snap options
    snap_steps snap_data;
    /// The grid of the Scene view.
    view_grid grid_data;
    billboard_gizmos billboard_data;
    gizmos_data gizmos;

    inverse_kinematics ik_data;
    
    // Current editing mode
    editing_mode current_mode = editing_mode::scene;
    
    // Currently edited prefab
    asset_handle<prefab> edited_prefab;
    
    // The entity created from the prefab that we're editing
    entt::handle prefab_entity;
    
    // Separate scene for prefab editing
    scene prefab_scene{"prefab_scene"};


    void sanity_check_selection_data()
    {
        if(selection_data.objects.empty())
        {
            selection_data = {};
        }
    }

    /**
     * @brief Drops an entity and everything under it from the selection and the focus without an undo step.
     *
     * For an action that destroys entities as part of its own do or undo: a selection step recorded from there would
     * take the place of the redo history. The entities under it are destroyed with it, so they leave too.
     */
    void forget_entity(entt::handle entity)
    {
        forget_entities({entity});
    }
    /// The same for several entities of one scene, in one pass over the selection.
    void forget_entities(const std::vector<entt::handle>& entities);

    // Helper method to restore selection from a snapshot (used by actions)
    void restore_selection_impl(const std::vector<entt::meta_any>& selection_snapshot)
    {
        selection_data.objects.clear();
        for (const auto& obj : selection_snapshot)
        {
            // Only add valid selections
            if (obj)
            {
                // Check if it's an entity handle and if it's still valid
                if (obj.type() == entt::resolve<entt::handle>())
                {
                    auto handle = obj.cast<const entt::handle&>();
                    if (handle && handle.valid())
                    {
                        selection_data.objects.emplace_back(obj);
                    }
                }
                else
                {
                    // For non-entity selections (like asset handles), just add them
                    selection_data.objects.emplace_back(obj);
                }
            }
        }
        sanity_check_selection_data();
    }

    private:
    template<typename T>
    auto is_selected_impl(const T& entry, const entt::meta_any& selected) -> bool
    {
        if(selected.type() != entt::resolve<T>())
        {
            return false;
        }

        return selected.cast<const T&>() == entry;
    }

    /// Queues the undo step from @p old_selection to what is selected now; none when nothing changed.
    void queue_selection_step(const std::string& name, const std::vector<entt::meta_any>& old_selection, bool is_select);
    /// Whether an object of any kind is selected.
    auto is_object_selected(const entt::meta_any& object) const -> bool;

    // Internal implementation methods that perform selection without creating actions
    template<typename T>
    void select_impl(const T& entry, select_mode mode = select_mode::normal)
    {
        focus(entry);
        switch(mode)
        {
            case select_mode::normal:
            {
                selection_data.anchor = entry;
                selection_data.objects.clear();
                selection_data.objects.emplace_back(entry);
                break;
            }
            case select_mode::ctrl:
            {
                selection_data.anchor = entry;
                if(!selection_data.objects.empty())
                {
                    if(!selection_data.objects.back())
                    {
                        selection_data.objects.clear();
                    }
                }

                if(!is_selected(entry))
                {
                    selection_data.objects.emplace_back(entry);
                }
                else
                {
                    unselect_impl(entry);
                }
                break;
            }
            case select_mode::shift:
            {
                if(!selection_data.objects.empty())
                {
                    if(!selection_data.objects.back())
                    {
                        selection_data.objects.clear();
                    }
                }

                if(!is_selected(entry))
                {
                    selection_data.objects.emplace_back(entry);
                }
                else
                {
                    // make it active
                    unselect_impl(entry);

                    // It may have been the only one selected.
                    if(!selection_data.objects.empty() && !selection_data.objects.back())
                    {
                        selection_data.objects.clear();
                    }
                    selection_data.objects.emplace_back(entry);
                }
                break;
            }
            default:
                break;
        }

        sanity_check_selection_data();
    }

    template<typename T>
    void unselect_impl(const T& entry)
    {
        std::erase_if(selection_data.objects,
                      [&](const auto& el)
                      {
                          return is_selected_impl(entry, el);
                      });
        sanity_check_selection_data();
    }

    /// What a scene held when play started or ended or the scripts were rebuilt.
    struct scene_cache
    {
        std::stringstream cache;
        asset_handle<scene_prefab> cache_source;
    };

    struct selection_cache
    {
        std::vector<hpp::uuid> uids;
    };

    /// By the scene itself, not its tag, which several scenes may share.
    std::map<const scene*, scene_cache> caches_;
    selection_cache selection_cache_;
    void save_selection(rtti::context& ctx);
    void save_checkpoint(rtti::context& ctx, scene& scn);
    void load_checkpoint(rtti::context& ctx, scene& scn, bool recover_selection = false);

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);

    bool waiting_for_compilation_before_play_{};
    bool has_unsaved_changes_{};
    /// has_unsaved_changes_ when play started: play edits go with the play scene, so play end puts it back.
    bool has_unsaved_changes_before_play_{};
    bool prefab_has_unsaved_changes_{};
    /// get_edit_revision.
    uint64_t edit_revision_{};
    

    // Prompts the user to save changes and returns true if changes should be saved
    /// Asks whether to save the open prefab. on_save returns whether it saved; on a failed save on_continue is not
    /// called, so the prefab stays open with its edits.
    auto prompt_save_changes(rtti::context& ctx, const std::function<bool()>& on_save, const std::function<void()>& on_continue) -> bool;
};
} // namespace unravel

