#pragma once

#include <base/basetypes.hpp>
#include <context/context.hpp>

#include <engine/assets/asset_handle.h>
#include <engine/defaults/defaults.h>
#include <engine/ecs/prefab.h>
#include <engine/physics/ragdoll_builder.h>
#include <engine/physics/shape_fit.h>
#include <engine/rendering/material_instance.h>
#include <engine/threading/threader.h>
#include <logging/logging.h>

#include <filesystem/filesystem.h>
#include <hpp/optional.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace unravel
{

struct editing_action_t;
struct sequence_action_t;
struct asset_meta;
struct animation_controller;
class material;
class destructible;

struct play_state_info
{
    std::string phase{"inactive"};
    bool is_active{false};
    bool is_paused{false};
    bool is_splash{false};
    bool is_simulation_running{false};
    uint64_t frames_running{0};
    uint64_t frames_simulated{0};
};

struct selection_info
{
    std::string active_entity_id;
    std::vector<std::string> entity_ids;
};

struct log_query_entry
{
    uint64_t id{0};
    level::level_enum level{level::off};
    std::string text;
    std::string filename;
    std::string funcname;
    int line{0};
    /// A device system's line of a game on a device, which the Console hides by default.
    bool is_device_system{};
};

/**
 * @brief One content-browser-style import entry (external path -> project folder).
 */
struct import_files_item
{
    std::string source_path;
    std::string dest_path;
    std::string dest_key;
    bool is_directory{false};
};

/// What an import does with a file that exists at its destination.
enum class import_existing : uint8_t
{
    /// Replaces it under the id it has. The project's trash keeps a copy of the replaced file.
    replace,
    /// Leaves it as it is and imports the others.
    skip,
};

/**
 * @brief Batch import result: resolved items plus one future for the whole copy job.
 *
 * When async, `future` is a single thread-pool job that copies every item (watcher paused
 * for the batch). When sync, `future` is already ready with the overall success flag.
 */
struct import_files_result
{
    std::vector<import_files_item> items;
    tpp::shared_future<bool> future;
};

/**
 * @brief What editor_actions::auto_setup_ragdoll made.
 */
struct ragdoll_auto_setup_result
{
    /// The bodies and pairs built, or why nothing was (build.ok false, the reason in build.error).
    ragdoll_build_result build;
    /// The ragdoll's bodies or never-colliding pairs changed, as one undo step.
    bool is_changed{false};
};

/**
 * @brief What editor_actions::make_destructible_from_model set.
 */
struct destructible_from_model_result
{
    /// The Destructible set on the entity's component; empty when nothing was set.
    asset_handle<destructible> asset;
    /// Why nothing was set; empty when the asset was.
    std::string error;
};

/**
 * @brief What editor_actions::set_post_process_material changes on an entry. Unset fields keep the entry's value; a
 *        new entry starts enabled at weight 1.
 */
struct post_process_material_change
{
    hpp::optional<float> weight;
    hpp::optional<bool> enabled;
    /// The entry's overrides of the material's parameters and textures, replacing the ones it has.
    hpp::optional<material_instance> overrides;
};

/**
 * @brief Where editor_actions::set_post_process_material put a post-process material.
 */
struct post_process_material_placement
{
    /// The volume or camera holding the entry; empty when nothing changed, the reason in error.
    entt::handle entity;
    /// The entry's index in the entity's Post Process Materials.
    size_t index{};
    /// The entity had no entry of the material.
    bool added{false};
    /// A global volume was made for it: the scene had none.
    bool created_volume{false};
    std::string error;
};

struct editor_actions
{
    static auto new_scene(rtti::context& ctx) -> bool;
    static auto open_scene(rtti::context& ctx) -> bool;
    /**
     * @brief Opens a scene in place of the open one, asking to save that first.
     *
     * A scene this editor does not open is refused before anything of the open scene changes; the reason is logged
     * and shown, and also written to @p problem when given.
     * @return False when the scene is refused; otherwise what prompt_save_scene returns.
     */
    static auto open_scene_from_asset(rtti::context& ctx,
                                      const asset_handle<scene_prefab>& asset,
                                      std::string* problem = nullptr) -> bool;

    /**
     * @brief Why this editor cannot open a scene file, in full sentences, or empty when it can: the reason
     * find_document_problem gives (a newer engine wrote it, it is empty or not JSON, it is not a scene), which is
     * why the scene loaders refuse it, and that the file is safe.
     */
    static auto find_newer_scene_problem(const asset_handle<scene_prefab>& asset) -> std::string;
    /**
     * @brief Why this editor cannot open a prefab file, or empty when it can, as for a scene. A prefab refused
     * here is refused by the loaders and by Apply to Prefab, so nothing of this editor writes over it.
     */
    static auto find_newer_prefab_problem(const asset_handle<prefab>& asset) -> std::string;

    /**
     * @brief Opens the Animation Controller editor on a controller asset.
     */
    static void open_animation_controller(rtti::context& ctx, const asset_handle<animation_controller>& asset);
    /// Opens graph material @p asset in the Material Graph window. False for a material that is not a graph.
    static auto open_material_graph(rtti::context& ctx, const asset_handle<material>& asset) -> bool;

    /// Opens the graph file (.mgraph) at @p absolute_path in the Material Graph window: a material function of the
    /// project is edited in place.
    static auto open_material_graph_file(rtti::context& ctx, const std::string& absolute_path) -> bool;

    /**
     * @brief Opens @p asset in the Material Graph window without asking anything: refused, with @p error saying why,
     * where open_material_graph would ask the user to discard an unsaved untitled graph, and for a material that is not
     * a graph. For callers no one answers, such as tools.
     */
    static auto open_material_graph_without_asking(rtti::context& ctx, const asset_handle<material>& asset, std::string& error)
        -> bool;
    static auto save_scene(rtti::context& ctx) -> bool;
    static auto save_scene_as(rtti::context& ctx) -> bool;
    /**
     * @brief Asks to save the changes of the open scene, and of the prefab open in prefab mode, before something takes
     * the scene's place, then calls @p on_continue: at once when nothing is unsaved, else once the user saved or chose
     * not to. It is not called when the user cancels or a save fails, which leaves everything as it is.
     * @return False in play mode, where @p on_continue runs without a question; the play scene is never saved.
     */
    static auto prompt_save_scene(rtti::context& ctx, const std::function<void()>& on_continue) -> bool;

    /**
     * @brief Asks to save everything an end of the project's session would lose, then calls @p on_continue as
     * prompt_save_scene does: ends play first, so the edited scene is back with its unsaved changes, then asks about
     * the untitled graph of the Material Graph window and about the scene. For quitting, restarting, and closing or
     * reloading the project.
     */
    static void prompt_save_before_leaving(rtti::context& ctx, const std::function<void()>& on_continue);

    /**
     * @brief Non-modal scene load (shared by File menu + MCP). Clears edit state, loads asset,
     * syncs prefabs, clears unsaved flag, and updates project opened_scene. Returns false on failure.
     */
    static auto load_scene_from_asset(rtti::context& ctx,
                                      const asset_handle<scene_prefab>& asset,
                                      std::string* error = nullptr) -> bool;

    /**
     * @brief Non-modal new scene from preset (shared by create-scene modal + MCP). Cancels any
     * pending create-scene modal, builds defaults::create_scene_from_preset, clears opened_scene.
     */
    static auto new_scene_from_preset(rtti::context& ctx, defaults::scene_preset preset) -> bool;

    /**
     * @brief Atomic-save active scene to path/key. When update_source is true, sets scene.source
     * and project opened_scene. Returns false on play mode or write failure.
     *
     * The scene is compiled before this returns (asset_watcher::compile_now), so a load of it
     * that follows reads what was saved.
     */
    static auto save_scene_to_path(rtti::context& ctx,
                                   const fs::path& path,
                                   bool update_source = true,
                                   bool show_notification = true) -> bool;

    static auto close_project(rtti::context& ctx) -> bool;
    static auto reload_project(rtti::context& ctx) -> bool;
    /// Restarts the editor once the unsaved work is dealt with (prompt_save_before_leaving). Not while a deploy runs.
    static void restart_editor(rtti::context& ctx);
    /// Quits the editor once the unsaved work is dealt with (prompt_save_before_leaving). Not while a deploy runs.
    static void quit_editor(rtti::context& ctx);

    /**
     * @brief Saves the prefab open in prefab mode and leaves prefab mode, then saves the open scene as save_scene
     * does: an untitled scene asks where, in a dialog the system draws. Shows nothing the editor draws, so it works
     * when the editor cannot draw.
     * @return False when something stays unsaved: a write failed, which keeps prefab mode and its edits, or the user
     * cancelled the location of an untitled scene.
     */
    static auto save_open_work(rtti::context& ctx) -> bool;

    /**
     * @brief What the editor does once the graphics device is lost and it draws nothing more: stops play, which
     * brings the edited scene back, asks in a box the system draws whether to save the unsaved work, then restarts
     * the editor, which starts a new device, or quits; it quits where it cannot start again (engine::can_restart).
     * Asks again when the work could not be saved.
     */
    static void recover_from_lost_device(rtti::context& ctx);

    /// The folder the game keeps its preferences and saves in (user:/). The game deployed for this computer uses the
    /// same folder.
    static auto get_game_data_folder() -> fs::path;
    /// Shows the game data folder in the system's file browser, making it first when the game has written nothing
    /// yet. False with @p error set when no project is open or the folder cannot be made.
    static auto open_game_data_folder(rtti::context& ctx, std::string* error = nullptr) -> bool;
    /**
     * @brief Forgets every preference the game keeps and queues the delete of their file. Edit mode only.
     * @param job Receives the delete's user_file_queue id, whose outcome is kept until the caller forgets it; 0 when
     *        nothing was queued.
     * @return False with @p error set while playing or with no project open.
     */
    static auto delete_game_preferences(rtti::context& ctx, uint32_t& job, std::string* error = nullptr) -> bool;
    /// Queues the delete of every save slot of the game. Edit mode only, as delete_game_preferences.
    static auto delete_game_saves(rtti::context& ctx, uint32_t& job, std::string* error = nullptr) -> bool;

    static void recompile_shaders(const std::string& group = "");
    static void recompile_textures(const std::string& group = "");
    /// Recompiles the textures in @p group whose manifest records other compile parameters than they resolve to now:
    /// after the project's texture defaults changed, the ones those defaults reach.
    static void recompile_outdated_textures(const std::string& group);
    /// Recompiles the audio clips in @p group whose manifest records other compile parameters than they resolve to
    /// now: after the project's audio default changed, the ones it reaches.
    static void recompile_outdated_audio_clips(const std::string& group);
    /// Recompiles the models in @p group whose manifest records other compile parameters than they resolve to now: after the
    /// project's model defaults changed, the ones those defaults reach.
    static void recompile_outdated_meshes(const std::string& group);
    /// Writes an asset's import settings (@p meta: the asset database's entry, or an edited copy of it) to the
    /// .meta file beside the asset @p key names and gives them to the asset database; the asset watcher then
    /// imports the asset again with them. False for an asset that is not the project's
    /// (asset_actions::is_project_asset), which keeps the settings it ships with.
    static auto save_import_settings(const std::string& key, const asset_meta& meta) -> bool;

    /**
     * @brief Writes @p root and everything under it as the prefab file @p path (an absolute path, or a key such
     *        as "app:/data/Tree.pfb") and compiles it before returning (asset_watcher::compile_now), so the
     *        prefab's asset holds what was written: an instance synced or a prefab placed next uses it. Every
     *        editor save of a prefab from its entities goes through here.
     * @return Whether the file was written. A compile that fails is logged and shown on the asset.
     */
    static auto save_prefab_file(rtti::context& ctx, const fs::path& path, entt::handle root) -> bool;

    /**
     * @brief Writes `entity` and its children to a prefab file and, with `attach`, makes the entity
     *        an instance of it - what dropping an entity on the Content Browser does.
     *
     * The entity becomes the source of the new prefab, so nothing of it is overridden: its old prefab
     * bookkeeping (overrides, instance id and document) is reset, and a nested-instance slot it
     * filled is stated removed on its container.
     *
     * @param prefab_path Absolute path of the .pfb to write; its folder must exist.
     * @return The prefab, or an empty handle when the file could not be written.
     */
    static auto save_entity_as_prefab(rtti::context& ctx, entt::handle entity, const fs::path& prefab_path, bool attach)
        -> asset_handle<prefab>;
    /// One-time migration: tags textures referenced by material slots with their
    /// authored color space (base color/emissive = sRGB, data maps = linear), and
    /// normal maps as normal maps (two channels), and recompiles the changed ones.
    /// An explicit (non-automatic) color space or type is left untouched. Returns
    /// the number of textures tagged.
    static auto migrate_texture_color_spaces(const std::string& group = "") -> size_t;
    /// Re-saves every prefab and scene in the project in the current format: nested prefabs
    /// before the prefabs that contain them (a container must never name a nested asset's
    /// slots), scenes last. Returns the number of files rewritten; `total_count` receives how
    /// many were attempted.
    static auto migrate_prefabs(rtti::context& ctx, size_t* total_count = nullptr) -> size_t;
    static void recompile_ui(const std::string& group = "");
    static void recompile_scripts(const std::string& group = "");
    /// Builds the project's C# scripts debuggable (true, slower) or optimized (false). Only a real change goes
    /// through: it recompiles and reloads every script. Returns whether the mode changed.
    static auto set_script_debug_mode(bool is_debug_mode) -> bool;
    static void recompile_meshes(const std::string& group = "");
    static void recompile_all(const std::string& group = "");
    static void generate_script_workspace();
    static void open_workspace_on_file(const fs::path& file, int line = 1);

    /**
     * @brief Flags every reflection probe across all loaded scenes for rebuild.
     *
     * Backs the editor's "Build Reflection Captures" menu item. When force_full_first_frame
     * is true, each probe bakes its faces as fast as the frame's face budget allows
     * (graphics.reflection_probe_faces_per_frame); when false, bakes are also time-sliced by
     * each probe's Faces Per Frame.
     *
     * @return Number of probes that were flagged.
     */
    static auto rebuild_reflection_probes(rtti::context& ctx, bool force_full_first_frame = true) -> size_t;

    // Play mode (shared by header UI + MCP)
    static auto can_enter_play(rtti::context& ctx, std::string* error = nullptr) -> bool;
    static auto get_play_state(rtti::context& ctx) -> play_state_info;
    static auto set_play_active(rtti::context& ctx,
                                bool active,
                                bool allow_splash,
                                std::string* error = nullptr) -> bool;
    static auto toggle_play(rtti::context& ctx, bool allow_splash, std::string* error = nullptr) -> bool;
    static auto set_play_paused(rtti::context& ctx, bool paused, std::string* error = nullptr) -> bool;
    static auto skip_play_frame(rtti::context& ctx, std::string* error = nullptr) -> bool;

    // Selection (entity handles only for Phase A)
    static auto get_selection(rtti::context& ctx) -> selection_info;
    static auto set_selection(rtti::context& ctx,
                              const std::vector<std::string>& entity_ids,
                              bool add = false,
                              std::string* error = nullptr) -> bool;
    static void clear_selection(rtti::context& ctx);
    /// Selects the asset at @p key as a content browser click does, so the inspector shows it. Textures,
    /// materials, meshes, prefabs and scenes.
    static auto select_asset(rtti::context& ctx, const std::string& key, std::string* error = nullptr, bool add = false) -> bool;
    /// The asset at @p key as the object the editor selects and inspects (its handle); empty while the asset
    /// database does not know the key, as for a file still being imported. Selects nothing.
    static auto find_asset_object(rtti::context& ctx, const std::string& key) -> entt::meta_any;
    /// The key of the asset @p object is a handle of ("engine:/data/materials/standard.mat"); empty for an entity
    /// and for anything else that is no asset.
    static auto get_asset_key(const entt::meta_any& object) -> std::string;
    /// The file or folder @p object, one the Content Browser selects, stands for: an asset's source file, or the path
    /// it is. Empty for an entity.
    static auto get_entry_path(const entt::meta_any& object) -> fs::path;
    /// What an action on @p entity acts on, such as a menu item: the selection when it is part of that, else it alone.
    static auto get_action_entities(rtti::context& ctx, entt::handle entity) -> std::vector<entt::handle>;
    /// What a drag of @p entity carries: what an action on it acts on, without what moves along with a parent in it.
    static auto get_dragged_entities(rtti::context& ctx, entt::handle entity) -> std::vector<entt::handle>;
    /// The selected files and folders that lie in @p folder, without those a search in the Content Browser hides: no
    /// action reaches an entry the user does not see.
    static auto get_selected_entries(rtti::context& ctx, const fs::path& folder) -> std::vector<fs::path>;
    /// What an action on the file or folder at @p path of the Content Browser acts on, such as a menu item or a drag:
    /// everything selected in its folder when it is part of that, else it alone.
    static auto get_action_entries(rtti::context& ctx, const fs::path& path) -> std::vector<fs::path>;
    /// Takes files and folders, and what lies in those folders, out of the selection, as after deleting them.
    static void unselect_entries(rtti::context& ctx, const std::vector<fs::path>& paths);

    /// Makes the entity of a model or a prefab at @p key in a scene.
    using asset_entity_factory_t = std::function<entt::handle(scene& scn, const std::string& key, bool is_prefab)>;
    /**
     * @brief Queues the making of an entity for each model and prefab among @p paths in the active scene, as one undo
     *        step, and selects them.
     */
    static void queue_create_from_assets(rtti::context& ctx,
                                         const std::vector<fs::path>& paths,
                                         const asset_entity_factory_t& create_entity);
    /**
     * @brief Copies the asset @p key names into the project with its import settings
     *        (asset_actions::copy_asset_into_project): into the folder the Content Browser shows, under the asset's
     *        name or the first free "name (n)", and shows the copy there. A notification says what went wrong.
     * @return The copy's key, which the asset watcher has still to import; empty when the copy failed.
     */
    static auto duplicate_asset_into_project(rtti::context& ctx, const std::string& key) -> std::string;
    /// Shows the file or folder at @p key in the Content Browser, as an asset field's locate button does: the
    /// browser opens the folder that holds it, scrolls to it and rings it. The Content panel comes to the front.
    static auto reveal_in_content_browser(rtti::context& ctx, const std::string& key, std::string* error = nullptr)
        -> bool;
    /// Opens the Project Settings window at the category named @p category (its sidebar label); another name keeps the
    /// current page.
    static auto open_project_settings(rtti::context& ctx,
                                      const std::string& category,
                                      std::string* error = nullptr) -> bool;
    /// Opens the Deploy window, as the header's Deploy button does.
    static auto open_deploy_window(rtti::context& ctx, std::string* error = nullptr) -> bool;

    // Console log history
    static auto get_recent_logs(rtti::context& ctx,
                                level::level_enum min_level,
                                size_t max_count,
                                uint64_t after_id = 0) -> std::vector<log_query_entry>;

    // Entity inspect
    static auto inspect_entity(rtti::context& ctx,
                               const std::string& entity_id,
                               bool include_components,
                               std::string* error = nullptr) -> std::string;

    // Panel focus (ImGui dock tabs)
    static auto focus_scene_panel(rtti::context& ctx, std::string* error = nullptr) -> bool;
    static auto focus_game_panel(rtti::context& ctx, std::string* error = nullptr) -> bool;
    /// Opens the MCP Server window, as the header's MCP indicator does.
    static auto show_mcp_window(rtti::context& ctx, std::string* error = nullptr) -> bool;
    /// Opens the Material Graph window, as Windows > Material Graph does.
    static auto show_material_graph_window(rtti::context& ctx, std::string* error = nullptr) -> bool;
    /// Shows the Project Audit window, as Windows > Project Audit does.
    static auto show_audit_window(rtti::context& ctx, std::string* error = nullptr) -> bool;

    /**
     * @brief Focus/raise the OS main window so asset watcher and similar focus-gated
     * work can run (e.g. after MCP creates materials while Cursor has focus).
     */
    static auto request_main_window_focus(rtti::context& ctx, std::string* error = nullptr) -> bool;

    /**
     * @brief Rebuilds the armatures that mesh changes left pending, as undo steps of the change.
     *
     * A model's new mesh binds its own node entities: the nodes it needs that no existing child
     * provides are created, and the old mesh's nodes it does not bind again are deleted. Both
     * steps record their entities, so undoing them puts back the old nodes with their ids.
     * @return The executed steps, empty when no rebuild was pending.
     */
    static auto rebuild_pending_armatures(rtti::context& ctx) -> std::vector<std::shared_ptr<editing_action_t>>;

    /**
     * @brief The collider shape that fits the mesh @p entity's Model component draws (make_shape_for_mesh); empty for an
     *        entity that draws no mesh. Waits for a mesh that still loads.
     */
    static auto find_shape_for_model(entt::handle entity) -> hpp::optional<physics_compound_shape>;

    /**
     * @brief Gives the bodies of @p entities nothing can collide with (find_body_shape_problem) the shape
     *        that fits their model, as one undo step. On a prefab instance the shapes become an override.
     */
    static void fit_physics_shapes_to_models(rtti::context& ctx, const std::vector<entt::handle>& entities);

    /**
     * @brief Ragdoll Auto Setup, shared by the Ragdoll inspector and MCP: gives the ragdoll on @p owner the bodies
     *        build_humanoid_ragdoll makes for its model, as one undo step. On a prefab instance the changed fields
     *        become overrides.
     *
     * Refused, with the reason in build.error, in play mode, on an entity without a ragdoll and a model component,
     * and for a total mass that is not above 0 kg. A failed build, or one that matches the bodies and pairs the
     * ragdoll has, changes nothing and records no undo step.
     */
    static auto auto_setup_ragdoll(rtti::context& ctx, entt::handle owner, const ragdoll_build_options& options)
        -> ragdoll_auto_setup_result;

    /**
     * @brief Make From Model, shared by the Destructible inspector and MCP: sets on the Destructible component of
     *        @p owner the asset that cuts the mesh its Model component draws
     *        (asset_actions::get_or_create_destructible_for_model), as one undo step. On a prefab instance the asset
     *        becomes an override.
     *
     * Refused, with the reason in error, for what find_destructible_from_model_problem names, and when a new asset
     * could not be saved.
     */
    static auto make_destructible_from_model(rtti::context& ctx, entt::handle owner) -> destructible_from_model_result;

    /**
     * @brief Why make_destructible_from_model would refuse @p owner, as a full sentence: play mode, an entity without a
     *        Destructible and a Model component, or a Model component that draws no mesh. Empty when it would not.
     */
    static auto find_destructible_from_model_problem(rtti::context& ctx, entt::handle owner) -> std::string;

    /**
     * @brief Runs the Post Process material @p mat on @p target - a volume or a camera - or, with no target, on the
     *        scene's global volume (defaults::find_global_volume; a Global Volume is made when there is none), as one
     *        undo step. The entity's entry of the material changes by @p change, or a new entry is added; the Post
     *        Process Materials component is added when the entity lacks it. A change that changes nothing records no
     *        undo step. Shared by the Material Graph window, the Scene view drop and MCP.
     *
     * Refused, with the reason in error, for what find_post_process_material_problem names.
     */
    static auto set_post_process_material(rtti::context& ctx,
                                          scene& scn,
                                          entt::handle target,
                                          const asset_handle<material>& mat,
                                          const post_process_material_change& change) -> post_process_material_placement;

    /**
     * @brief Why set_post_process_material would refuse @p mat on @p target (empty: the scene's global volume): play
     *        mode, a material that is no Post Process material, an entity that is neither a volume nor a camera.
     *        Empty when it would not.
     */
    static auto find_post_process_material_problem(rtti::context& ctx, entt::handle target, const asset_handle<material>& mat)
        -> std::string;

    /**
     * @brief Adds set_post_process_material's change to @p sequence, for a caller that makes several such changes one
     *        undo step. Nothing changes until the sequence runs; the step finds the global volume then, so one an
     *        earlier step made is used. @p placement is filled when it runs, and @p ctx, @p scn and @p placement must
     *        outlive that first run. Check find_post_process_material_problem first.
     */
    static void add_post_process_material_step(rtti::context& ctx,
                                               scene& scn,
                                               entt::handle target,
                                               const asset_handle<material>& mat,
                                               const post_process_material_change& change,
                                               sequence_action_t& sequence,
                                               post_process_material_placement& placement);

    /**
     * @brief Takes the entry of @p mat off @p target's Post Process Materials, as one undo step.
     * @return False, with the reason in @p error, for what find_post_process_material_removal_problem names.
     */
    static auto remove_post_process_material(rtti::context& ctx,
                                             entt::handle target,
                                             const asset_handle<material>& mat,
                                             std::string& error) -> bool;

    /**
     * @brief Why remove_post_process_material would refuse: play mode, or @p target has no entry of @p mat. Empty
     *        when it would not.
     */
    static auto find_post_process_material_removal_problem(rtti::context& ctx,
                                                           entt::handle target,
                                                           const asset_handle<material>& mat) -> std::string;

    /**
     * @brief Adds remove_post_process_material's change to @p sequence, for a caller that makes several such changes
     *        one undo step. Nothing changes until the sequence runs. Check
     *        find_post_process_material_removal_problem first.
     */
    static void add_remove_post_process_material_step(entt::handle target,
                                                      const asset_handle<material>& mat,
                                                      sequence_action_t& sequence);

    /**
     * @brief Where import_files copies each of @p paths: target_path / the source's file name,
     * a directory with its whole tree. A source that is its own destination is left out. Nothing is copied.
     */
    static auto resolve_import_items(const std::vector<std::string>& paths, const fs::path& target_path)
        -> std::vector<import_files_item>;

    /// The absolute paths of the existing files an import of @p items lands on, .meta files left out.
    static auto collect_overwritten_files(const std::vector<import_files_item>& items) -> std::vector<fs::path>;

    /**
     * @brief Copy external files/folders into target_path (content-browser Import parity).
     *
     * Resolves item destinations immediately. Copies run as one batch with the filesystem
     * watcher paused so multi-file assets (glTF + .bin + textures) are never observed
     * incomplete. When async is true (default), schedules a single thread-pool job and
     * returns immediately - call wait_import_jobs before treating destinations as present.
     * When async is false, copies on the calling thread and returns a ready future.
     * Asset compilation remains asynchronous via the asset watcher after resume.
     * Files that exist already are treated as @p existing says. Nothing is copied when the files to replace cannot
     * be kept in the trash (asset_actions::copy_to_trash).
     */
    static auto import_files(rtti::context& ctx,
                             const std::vector<std::string>& paths,
                             const fs::path& target_path,
                             bool async = true,
                             import_existing existing = import_existing::replace) -> import_files_result;

    /**
     * @brief Block until the batch import copy job completes or timeout elapses.
     * @return true when the job finished successfully within timeout.
     */
    static auto wait_import_jobs(import_files_result& result,
                                 std::chrono::milliseconds timeout) -> bool;

};

} // namespace unravel
