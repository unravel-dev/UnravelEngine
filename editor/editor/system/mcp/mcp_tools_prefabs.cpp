#include "mcp_tools_common.h"
#include "mcp_asset_lookup.h"
#include "mcp_project_paths.h"

#include <editor/editing/editing_manager.h>
#include <editor/editing/editor_actions.h>
#include <engine/ecs/prefab.h>
#include <uuid/generate_uuid.h>

#include <string>

namespace unravel::mcp
{
namespace
{

auto resolve_prefab(rtti::context& ctx, const std::string& key_or_uid, std::string& error) -> asset_handle<prefab>
{
    return find_existing_asset<prefab>(ctx, to_asset_key(key_or_uid), error);
}

/// Reads the optional `save` argument. Prefab mode would otherwise ask with a modal dialog,
/// which no MCP client can answer, so an undecided caller is told to decide instead.
auto read_save_choice(const simdjson::dom::object& args,
                      const char* key,
                      editing_manager::save_option& out,
                      bool& provided) -> void
{
    bool save = false;
    provided = read_bool(args, key, save);
    out = save ? editing_manager::save_option::yes : editing_manager::save_option::no;
}

} // namespace

void register_prefab_tools(mcp_tool_registry& registry)
{
    registry.add(
        {.name = "prefab_open",
         .description =
             "Open a prefab (.pfb) for editing. While it is open every scene_* tool works on the prefab's "
             "contents instead of the scene; save with prefab_save, leave with prefab_close, and instances "
             "everywhere pick up the saved prefab. Switching from another prefab with unsaved edits needs "
             "save_current true or false.",
         .input_schema_json =
             R"json({"type":"object","properties":{"key":{"type":"string","description":"Prefab asset key or uid"},"save_current":{"type":"boolean","description":"When another prefab is open with unsaved edits: save them (true) or drop them (false)"}},"required":["key"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             if(!require_not_play_mode(ctx, error) || !require_open_project(ctx, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::string key;
             read_string(args, "key", key);
             if(key.empty())
             {
                 return {.text = "Provide key", .is_error = true};
             }
             auto target = resolve_prefab(ctx, key, error);
             // Prefab mode saves back to the file it opened, so only the project's own prefabs open here.
             if(!target || !require_project_data_asset(target.id(), error))
             {
                 return {.text = error, .is_error = true};
             }

             // Refused before the open prefab is touched, and without the editor's popup.
             if(const auto problem = editor_actions::find_newer_prefab_problem(target); !problem.empty())
             {
                 return {.text = problem, .is_error = true};
             }
             auto& em = ctx.get_cached<editing_manager>();
             if(em.is_prefab_mode() && em.edited_prefab != target)
             {
                 editing_manager::save_option save{};
                 bool provided = false;
                 read_save_choice(args, "save_current", save, provided);
                 if(em.has_unsaved_prefab_changes() && !provided)
                 {
                     return {.text = fmt::format("{} has unsaved edits; pass save_current true to save them or "
                                                 "false to drop them",
                                                 em.edited_prefab.id()),
                             .is_error = true};
                 }
                 em.exit_prefab_mode(ctx, save);
                 if(em.is_prefab_mode())
                 {
                     return {.text = fmt::format("{} was not saved, so it stays open (logs_get_recent says why)",
                                                 em.edited_prefab.id()),
                             .is_error = true};
                 }
             }

             em.enter_prefab_mode(ctx, target, false);
             if(!em.is_prefab_mode() || em.edited_prefab != target)
             {
                 return {.text = "The prefab did not open; see logs_get_recent", .is_error = true};
             }
             return {.text = fmt::format(R"({{"ok":true,"prefab_mode":{}}})", prefab_mode_status_json(em)),
                     .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::destructive});

    registry.add(
        {.name = "prefab_save",
         .description = "Save the prefab open in prefab mode. Every instance of it updates.",
         .input_schema_json = empty_object_schema(),
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object&) -> tool_result
         {
             std::string error;
             if(!require_not_play_mode(ctx, error))
             {
                 return {.text = error, .is_error = true};
             }
             auto& em = ctx.get_cached<editing_manager>();
             if(!em.is_prefab_mode())
             {
                 return {.text = "No prefab is open (prefab_open first)", .is_error = true};
             }
             if(!em.save_prefab_changes(ctx))
             {
                 return {.text = fmt::format("{} was not saved: its root entity is gone or the file could not be "
                                             "written (logs_get_recent says which); the edits stay unsaved",
                                             em.edited_prefab.id()),
                         .is_error = true};
             }
             return {.text = fmt::format(R"({{"ok":true,"prefab_mode":{}}})", prefab_mode_status_json(em)),
                     .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::destructive,
         .idempotent = true,
         .writes_project_files = true});

    registry.add(
        {.name = "prefab_close",
         .description =
             "Leave prefab mode and return to the scene. With unsaved edits pass save true or false - "
             "the editor would otherwise ask with a dialog.",
         .input_schema_json =
             R"json({"type":"object","properties":{"save":{"type":"boolean","description":"Save unsaved edits first (true) or drop them (false)"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             if(!require_not_play_mode(ctx, error))
             {
                 return {.text = error, .is_error = true};
             }
             auto& em = ctx.get_cached<editing_manager>();
             if(!em.is_prefab_mode())
             {
                 return {.text = R"({"ok":true,"was_open":false})", .is_error = false};
             }
             editing_manager::save_option save{};
             bool provided = false;
             read_save_choice(args, "save", save, provided);
             if(em.has_unsaved_prefab_changes() && !provided)
             {
                 return {.text = fmt::format("{} has unsaved edits; pass save true to save them or false to drop them",
                                             em.edited_prefab.id()),
                         .is_error = true};
             }
             const auto prefab_key = em.edited_prefab.id();
             em.exit_prefab_mode(ctx, save);
             if(em.is_prefab_mode())
             {
                 return {.text = fmt::format("{} was not saved, so prefab mode stays open with its edits "
                                             "(logs_get_recent says why); prefab_close with save false drops them",
                                             prefab_key),
                         .is_error = true};
             }
             return {.text = R"({"ok":true,"was_open":true})", .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::destructive,
         .writes_project_files = true});
}

} // namespace unravel::mcp
