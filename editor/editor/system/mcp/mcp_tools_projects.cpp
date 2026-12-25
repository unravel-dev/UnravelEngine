#include "mcp_tools_common.h"

#include <editor/editing/create_scene_modal.h>
#include <editor/editing/editing_manager.h>
#include <editor/hub/hub.h>
#include <editor/hub/panels/material_graph_panel/material_graph_panel.h>
#include <editor/system/mcp_manager.h>
#include <editor/system/project_manager.h>
#include <engine/defaults/defaults.h>
#include <engine/ecs/ecs.h>
#include <engine/saves/user_file_queue.h>
#include <filesystem/filesystem.h>

#include <chrono>
#include <thread>

namespace unravel::mcp
{
namespace
{

auto compat_to_string(project_manager::project_compat status) -> const char*
{
    switch(status)
    {
        case project_manager::project_compat::no_info_file:
            return "no_info_file";
        case project_manager::project_compat::ok:
            return "ok";
        case project_manager::project_compat::engine_older:
            return "engine_older";
        case project_manager::project_compat::engine_newer:
            return "engine_newer";
    }
    return "ok";
}

/// Why opening a folder needs `upgrade:true` (or `downgrade:true` for a project of a newer engine), or
/// empty when it opens as it is. The start page asks the same questions before opening such a folder.
auto compat_refusal(const fs::path& project_path, const project_manager::project_compat_report& report) -> std::string
{
    const auto path = project_path.generic_string();
    switch(report.status)
    {
        case project_manager::project_compat::ok:
            return {};
        case project_manager::project_compat::no_info_file:
            return path + " has no project.cfg: it is either not a project (make one with project_create) or a "
                          "legacy project. Pass upgrade:true only for a legacy project; opening writes project.cfg "
                          "and the project folders into it.";
        case project_manager::project_compat::engine_older:
            return path + " has been opened only by engine builds older than this one, the newest " +
                   report.on_disk.engine_version_newest.to_string() +
                   "; opening may re-save its files in newer formats. Back it up, then pass upgrade:true.";
        case project_manager::project_compat::engine_newer:
            return path + " has been opened by engine " + report.on_disk.engine_version_newest.to_string() +
                   ", a newer build than this one; files it saved may be in formats this engine cannot read, and "
                   "saving them would overwrite them. Use the newer engine, or back the project up and pass "
                   "downgrade:true.";
    }
    return {};
}

/// Lets go of the unsaved work the open project ends with: what release_unsaved_work does for the scene and the
/// prefab, and the untitled graph of the Material Graph window, which only the project's end takes away.
auto release_project_work(rtti::context& ctx, bool discard, std::string& error) -> bool
{
    // Asked first: a refusal changes nothing.
    if(!discard && ctx.get_cached<hub>().get_panels().get_material_graph_panel().has_unsaved_untitled_graph())
    {
        error = "The Material Graph window holds an untitled graph that was never saved: save it there first or pass "
                "force:true to discard it";
        return false;
    }
    return release_unsaved_work(ctx, discard, error);
}

/// How long game_data_delete waits for its deletes by default, and at most.
constexpr int64_t GAME_DATA_DELETE_DEFAULT_WAIT_MS = 10000;
constexpr int64_t GAME_DATA_DELETE_MAX_WAIT_MS = 60000;
constexpr auto GAME_DATA_DELETE_POLL_INTERVAL = std::chrono::milliseconds(16);

/// The deletes game_data_delete queued: user_file_queue ids, 0 for one not asked for.
struct game_data_delete_jobs
{
    uint32_t preferences{};
    uint32_t saves{};
    std::string error;
};

/// The name game_data_delete reports for @p state.
auto game_data_state_name(user_file_state state) -> const char*
{
    switch(state)
    {
        case user_file_state::queued:
            return "queued";
        case user_file_state::working:
            return "working";
        case user_file_state::done:
            return "done";
        case user_file_state::not_found:
            return "not_found";
        case user_file_state::failed:
            return "failed";
        case user_file_state::cancelled:
            return "cancelled";
    }
    return "cancelled";
}

/// Whether the delete @p job ended; true for 0, a delete not asked for.
auto is_game_data_delete_ended(const user_file_queue& queue, uint32_t job) -> bool
{
    return job == 0 || queue.is_ended(job);
}

/// The JSON field game_data_delete reports for the delete @p job (its state and, when it failed, why), and forgets
/// the job: one still running ends on its own, and the queue logs it if it fails.
auto take_game_data_delete_json(user_file_queue& queue, uint32_t job) -> std::string
{
    if(job == 0)
    {
        // Nothing was queued: there was no file to delete.
        return R"({"state":"not_found"})";
    }
    const auto state = queue.get_state(job);
    const auto error = queue.get_error(job);
    queue.forget(job);
    if(error.empty())
    {
        return fmt::format(R"({{"state":"{}"}})", game_data_state_name(state));
    }
    return fmt::format(R"({{"state":"{}","error":{}}})", game_data_state_name(state), make_json_string(error));
}

/// Why each scene the open project had open, or starts with, was refused when it opened, as a JSON array.
auto refused_scenes_json(const project_manager& pm) -> std::string
{
    std::string json = "[";
    for(const auto& problem : pm.get_refused_scenes())
    {
        json += (json.size() > 1 ? "," : "") + make_json_string(problem);
    }
    return json + "]";
}

} // namespace

void register_project_tools(mcp_tool_registry& registry)
{
    registry.add(
        {.name = "project_list_recent",
         .description = "List recent project directories with existence and compatibility status.",
         .input_schema_json = empty_object_schema(),
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object&) -> tool_result
         {
             if(!ctx.has<project_manager>())
             {
                 return {.text = "[]", .is_error = false};
             }

             auto& pm = ctx.get_cached<project_manager>();
             const auto& items = pm.get_editor_settings().projects.recent_projects;

             std::string json = "[";
             for(size_t i = 0; i < items.size(); ++i)
             {
                 if(i > 0)
                 {
                     json += ",";
                 }

                 fs::error_code ec;
                 const auto& path = items[i];
                 const bool exists = fs::exists(path, ec);
                 const auto report = pm.inspect_project(path);
                 json += fmt::format(
                     R"({{"index":{},"path":{},"exists":{},"compat":{},"guid":{},"engine_version_opened":{},)"
                     R"("engine_version_newest":{}}})",
                     i,
                     make_json_string(path.generic_string()),
                     exists ? "true" : "false",
                     make_json_string(compat_to_string(report.status)),
                     make_json_string(report.on_disk.project_guid),
                     make_json_string(report.on_disk.engine_version_opened.to_string()),
                     make_json_string(report.on_disk.engine_version_newest.to_string()));
             }
             json += "]";
             return {.text = json, .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "project_open",
         .description =
             "Open an existing project by path, recent:true, or recent_index. Refuses a folder that is "
             "not a project or was saved only by older engine builds unless upgrade:true - which writes project.cfg "
             "and the project's folders (data, settings, ...) into that folder, as the start page does after asking - "
             "one a newer engine build has opened unless downgrade:true, and unsaved edits in "
             "the open project unless force:true. Seeds a scene from preset when the project has none. "
             "scenes_not_opened says why the scene the project had open, or its startup scene, was refused (one a "
             "newer engine saved, say); a scene seeded from preset then takes its place.",
         .input_schema_json =
             R"json({"type":"object","properties":{"path":{"type":"string","description":"Absolute project folder"},"recent":{"type":"boolean","description":"Open the most recent project"},"recent_index":{"type":"integer","minimum":0},"preset":{"type":"string","enum":)json" + strings_to_json_array(get_scene_preset_names()) + R"json(,"description":"Scene seeded when the project has none; default medium"},"upgrade":{"type":"boolean","default":false,"description":"Open a legacy folder without project.cfg (project.cfg and the project folders are written into it), or a project saved by an older engine"},"downgrade":{"type":"boolean","default":false,"description":"Open a project saved by a newer engine"},"force":{"type":"boolean","default":false,"description":"Discard unsaved scene and prefab edits and an untitled graph of the Material Graph window"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& mcp = ctx.get_cached<mcp_manager>();

             std::string path_arg;
             read_string(args, "path", path_arg);
             bool recent = false;
             read_bool(args, "recent", recent);
             int64_t recent_index = -1;
             if(args["recent_index"].get(recent_index))
             {
                 recent_index = -1;
             }
             std::string preset_str = "medium";
             read_string(args, "preset", preset_str);
             bool force = false;
             read_bool(args, "force", force);
             bool upgrade = false;
             read_bool(args, "upgrade", upgrade);
             bool downgrade = false;
             read_bool(args, "downgrade", downgrade);

             auto result = mcp.invoke_on_main(
                 [&]() -> tool_result
                 {
                     std::string error;
                     if(!require_not_play_mode(ctx, error) || !require_not_deploying(ctx, error))
                     {
                         return {.text = error, .is_error = true};
                     }
                     if(!ctx.has<project_manager>())
                     {
                         return {.text = "project_manager unavailable", .is_error = true};
                     }

                     defaults::scene_preset preset{};
                     if(!defaults::parse_scene_preset(preset_str, preset))
                     {
                         return {.text = fmt::format("Invalid preset (use {})", fmt::join(get_scene_preset_names(), ", ")), .is_error = true};
                     }

                     auto& pm = ctx.get_cached<project_manager>();
                     fs::path project_path;
                     const auto& recent_projects = pm.get_editor_settings().projects.recent_projects;
                     if(recent)
                     {
                         if(recent_projects.empty())
                         {
                             return {.text = "No recent projects", .is_error = true};
                         }
                         project_path = recent_projects.front();
                     }
                     else if(recent_index >= 0)
                     {
                         if(static_cast<size_t>(recent_index) >= recent_projects.size())
                         {
                             return {.text = "recent_index out of range", .is_error = true};
                         }
                         project_path = recent_projects[static_cast<size_t>(recent_index)];
                     }
                     else if(!path_arg.empty())
                     {
                         project_path = fs::path(path_arg);
                     }
                     else
                     {
                         return {.text = "Provide path, recent:true, or recent_index", .is_error = true};
                     }

                     fs::error_code ec;
                     if(!project_path.is_absolute() || !fs::is_directory(project_path, ec))
                     {
                         return {.text = "Not an existing absolute project folder: " + project_path.generic_string(),
                                 .is_error = true};
                     }
                     const auto report = pm.inspect_project(project_path);
                     const bool accepts_mismatch =
                         report.status == project_manager::project_compat::engine_newer ? downgrade : upgrade;
                     if(const auto refusal = compat_refusal(project_path, report); !refusal.empty() && !accepts_mismatch)
                     {
                         return {.text = refusal, .is_error = true};
                     }
                     if(!release_project_work(ctx, force, error))
                     {
                         return {.text = error, .is_error = true};
                     }
                     if(!pm.open_project(ctx, project_path))
                     {
                         return {.text = "Failed to open project: " + project_path.generic_string(), .is_error = true};
                     }
                     if(pm.is_restart_pending())
                     {
                         return {.text = R"({"ok":true,"restarting":true,"note":"The project uses another renderer; )"
                                         R"(the editor restarts and opens it. Reconnect once editor_get_status )"
                                         R"(answers."})",
                                 .is_error = false};
                     }

                     bool created_from_preset = false;
                     if(create_scene_modal::complete_if_pending(preset))
                     {
                         created_from_preset = true;
                     }

                     return {.text = fmt::format(
                                 R"({{"ok":true,"project":{},"compat":{},"created_scene_from_preset":{},"preset":{},)"
                                 R"("scenes_not_opened":{}}})",
                                 project_info_json(pm),
                                 make_json_string(compat_to_string(report.status)),
                                 bool_to_json(created_from_preset),
                                 make_json_string(std::string(preset_str.empty() ? "medium" : preset_str)),
                                 refused_scenes_json(pm)),
                             .is_error = false};
                 },
                 std::chrono::milliseconds(120000));

             if(!result)
             {
                 return {.text = "Timed out opening project on main thread", .is_error = true};
             }
             return *result;
         },
         .mutates_scene = true,
         .requires_main_thread = false,
         .effect = tool_effect::destructive,
         .idempotent = true});

    registry.add(
        {.name = "project_create",
         .description =
             "Create a new project directory and open it. The directory must not exist or must be "
             "empty. Seeds a scene from preset (default medium) and writes the project's agent "
             "instructions. version_control git (the default) also writes a .gitignore file; it does "
             "not create a repository. Use project_open for a project that already exists.",
         .input_schema_json =
             R"json({"type":"object","properties":{"path":{"type":"string","description":"Absolute directory for the new project"},"preset":{"type":"string","enum":)json" + strings_to_json_array(get_scene_preset_names()) + R"json(,"description":"Scene seeded into the new project; default medium"},"version_control":{"type":"string","enum":["none","git"],"description":"Version control the new project is set up for; default git"},"force":{"type":"boolean","default":false,"description":"Discard unsaved scene and prefab edits and an untitled graph of the Material Graph window in the open project"}},"required":["path"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& mcp = ctx.get_cached<mcp_manager>();

             std::string path_arg;
             read_string(args, "path", path_arg);
             std::string preset_str = "medium";
             read_string(args, "preset", preset_str);
             std::string version_control_str = "git";
             read_string(args, "version_control", version_control_str);
             bool force = false;
             read_bool(args, "force", force);

             auto result = mcp.invoke_on_main(
                 [&]() -> tool_result
                 {
                     std::string error;
                     if(!require_not_play_mode(ctx, error) || !require_not_deploying(ctx, error))
                     {
                         return {.text = error, .is_error = true};
                     }
                     if(!ctx.has<project_manager>())
                     {
                         return {.text = "project_manager unavailable", .is_error = true};
                     }
                     if(path_arg.empty())
                     {
                         return {.text = "Provide path (an absolute directory for the new project)",
                                 .is_error = true};
                     }

                     defaults::scene_preset preset{};
                     if(!defaults::parse_scene_preset(preset_str, preset))
                     {
                         return {.text = fmt::format("Invalid preset (use {})", fmt::join(get_scene_preset_names(), ", ")), .is_error = true};
                     }
                     if(version_control_str != "none" && version_control_str != "git")
                     {
                         return {.text = "Invalid version_control (use none|git)", .is_error = true};
                     }
                     const auto version_control = version_control_str == "git" ? project_version_control::git
                                                                               : project_version_control::none;

                     auto& pm = ctx.get_cached<project_manager>();
                     std::string create_error;
                     if(!pm.can_create_project(fs::path(path_arg), &create_error))
                     {
                         // A folder with files in it may be a project already.
                         fs::error_code ec;
                         const bool has_files = fs::is_directory(fs::path(path_arg), ec) && !fs::is_empty(fs::path(path_arg), ec);
                         return {.text = create_error + (has_files ? " (project_open opens an existing project)" : ""),
                                 .is_error = true};
                     }
                     if(!release_project_work(ctx, force, error))
                     {
                         return {.text = error, .is_error = true};
                     }
                     if(!pm.create_project(ctx, fs::path(path_arg), version_control, &create_error))
                     {
                         return {.text = create_error,
                                 .is_error = true};
                     }

                     const bool created_from_preset = create_scene_modal::complete_if_pending(preset);
                     return {.text = fmt::format(
                                 R"({{"ok":true,"project":{},"created_scene_from_preset":{},"preset":{}}})",
                                 project_info_json(pm),
                                 bool_to_json(created_from_preset),
                                 make_json_string(preset_str)),
                             .is_error = false};
                 },
                 std::chrono::milliseconds(120000));

             if(!result)
             {
                 return {.text = "Timed out creating project on main thread", .is_error = true};
             }
             return *result;
         },
         .mutates_scene = true,
         .requires_main_thread = false,
         .effect = tool_effect::destructive});

    registry.add(
        {.name = "project_close",
         .description = "Close the current project. Refuses while the scene or prefab has unsaved edits, or the Material "
                        "Graph window holds an untitled graph that was never saved, unless force:true discards them.",
         .input_schema_json =
             R"({"type":"object","properties":{"force":{"type":"boolean","default":false,"description":"Discard unsaved scene and prefab edits and an untitled graph of the Material Graph window"}}})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             if(!require_not_play_mode(ctx, error) || !require_not_deploying(ctx, error))
             {
                 return {.text = error, .is_error = true};
             }
             if(!ctx.has<project_manager>())
             {
                 return {.text = "project_manager unavailable", .is_error = true};
             }

             auto& pm = ctx.get_cached<project_manager>();
             if(!pm.has_open_project())
             {
                 return {.text = R"({"ok":true,"was_open":false})", .is_error = false};
             }

             bool force = false;
             read_bool(args, "force", force);
             if(!release_project_work(ctx, force, error))
             {
                 return {.text = error, .is_error = true};
             }

             create_scene_modal::cancel_if_pending();
             pm.close_project(ctx);
             return {.text = R"({"ok":true,"was_open":true})", .is_error = false};
         },
         .mutates_scene = true,
         .effect = tool_effect::destructive,
         .idempotent = true});

    registry.add(
        {.name = "game_data_delete",
         .description =
             "Delete the data the game keeps while it runs, as Edit > Game Data does, so a play test starts as a "
             "first run: preferences:true forgets every value scripts keep with Preferences and deletes their file, "
             "saves:true deletes every save slot scripts wrote with Saves. The folder is the one the game deployed "
             "for this computer uses (editor_get_status project.game_data). Edit mode only. Waits up to wait_ms for "
             "the deletes and returns each one's state: done, not_found when there was nothing to delete, failed "
             "with the reason, or queued / working when the wait ended first (the delete still runs).",
         .input_schema_json =
             R"({"type":"object","properties":{"preferences":{"type":"boolean","default":false,"description":"Delete the preferences scripts keep"},"saves":{"type":"boolean","default":false,"description":"Delete every save slot"},"wait_ms":{"type":"integer","minimum":0,"maximum":60000,"default":10000,"description":"How long to wait for the deletes"}}})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& mcp = ctx.get_cached<mcp_manager>();
             bool delete_preferences = false;
             read_bool(args, "preferences", delete_preferences);
             bool delete_saves = false;
             read_bool(args, "saves", delete_saves);
             if(!delete_preferences && !delete_saves)
             {
                 return {.text = "Pass preferences:true, saves:true or both. Nothing was deleted.", .is_error = true};
             }
             const auto timeout =
                 read_timeout_ms(args, GAME_DATA_DELETE_DEFAULT_WAIT_MS, GAME_DATA_DELETE_MAX_WAIT_MS, "wait_ms");

             auto jobs = mcp.invoke_on_main(
                 [&]() -> game_data_delete_jobs
                 {
                     game_data_delete_jobs queued;
                     if(delete_preferences &&
                        !editor_actions::delete_game_preferences(ctx, queued.preferences, &queued.error))
                     {
                         return queued;
                     }
                     if(delete_saves)
                     {
                         editor_actions::delete_game_saves(ctx, queued.saves, &queued.error);
                     }
                     return queued;
                 });
             if(!jobs)
             {
                 return {.text = "The main thread did not take the call; nothing was deleted.", .is_error = true};
             }
             if(!jobs->error.empty())
             {
                 return {.text = jobs->error, .is_error = true};
             }

             const auto deadline = std::chrono::steady_clock::now() + timeout;
             while(std::chrono::steady_clock::now() < deadline)
             {
                 auto ended = mcp.invoke_on_main(
                     [&ctx, queued = *jobs]() -> bool
                     {
                         const auto& queue = ctx.get_cached<user_file_queue>();
                         return is_game_data_delete_ended(queue, queued.preferences) &&
                                is_game_data_delete_ended(queue, queued.saves);
                     });
                 // A poll the main thread did not take is asked again until the deadline.
                 if(ended && *ended)
                 {
                     break;
                 }
                 std::this_thread::sleep_for(GAME_DATA_DELETE_POLL_INTERVAL);
             }

             auto report = mcp.invoke_on_main(
                 [&ctx, queued = *jobs, delete_preferences, delete_saves]() -> std::string
                 {
                     auto& queue = ctx.get_cached<user_file_queue>();
                     std::string fields;
                     if(delete_preferences)
                     {
                         fields += ",\"preferences\":" + take_game_data_delete_json(queue, queued.preferences);
                     }
                     if(delete_saves)
                     {
                         fields += ",\"saves\":" + take_game_data_delete_json(queue, queued.saves);
                     }
                     return fmt::format(R"({{"ok":true,"folder":{}{}}})",
                                        make_json_string(editor_actions::get_game_data_folder().generic_string()),
                                        fields);
                 });
             if(!report)
             {
                 // The queue keeps the outcomes until they are forgotten.
                 mcp.post_on_main(
                     [&ctx, queued = *jobs]()
                     {
                         auto& queue = ctx.get_cached<user_file_queue>();
                         queue.forget(queued.preferences);
                         queue.forget(queued.saves);
                     });
                 return {.text = "The deletes were queued, but the main thread did not take the call that reads "
                                 "how they ended.",
                         .is_error = true};
             }
             return {.text = *report, .is_error = false};
         },
         .mutates_scene = false,
         .requires_main_thread = false,
         .effect = tool_effect::destructive,
         .idempotent = true});
}

} // namespace unravel::mcp
