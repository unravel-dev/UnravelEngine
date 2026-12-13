#include "mcp_component_utils.h"
#include "mcp_project_paths.h"
#include "mcp_tools_common.h"

#include <editor/assets/asset_actions.h>
#include <editor/editing/actions/actions.h>
#include <editor/editing/editor_actions.h>
#include <editor/editing/script_commands.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspector_script_members.h>
#include <editor/scripting/editor_script_system.h>
#include <editor/system/project_manager.h>
#include <editor/system/mcp_manager.h>
#include <engine/assets/asset_manager.h>
#include <asset_compiler/asset_compiler.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/assets/impl/asset_writer.h>
#include <engine/play_mode.h>
#include <engine/scripting/ecs/components/script_component.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/scripting/script.h>
#include <filesystem/filesystem.h>

#include <chrono>
#include <fstream>
#include <map>
#include <mutex>
#include <hpp/optional.hpp>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_map>

namespace unravel::mcp
{
namespace
{

/// Where generated scripts go when the caller names no folder.
constexpr const char* k_default_script_folder = "app:/data/scripts";

/// Script source files are written and built only in the project; engine scripts are shared.
constexpr const char* k_script_protocol = "app";

/// The source file of an entity's script of `type_name` (full or short C# name), as its script
/// component records it.
auto script_source_of(rtti::context& ctx,
                      const std::string& entity_id,
                      const std::string& type_name,
                      std::string& path,
                      std::string& error) -> bool
{
    auto* scn = ctx.get_cached<editing_manager>().get_active_scene(ctx);
    auto entity = scn && scn->registry ? find_entity(*scn, entity_id) : entt::handle{};
    const auto* script_comp = entity ? entity.try_get<script_component>() : nullptr;
    const auto position = script_comp ? find_script_position(entity, {type_name, 0}) : std::nullopt;
    if(!position)
    {
        error = "No script of type " + type_name + " on entity " + entity_id;
        return false;
    }
    const auto& script = script_comp->get_script_components()[position->index];
    if(script.pinned)
    {
        path = ctx.get_cached<script_system>().get_script_source_file(script.pinned->get_object().get_type()).string();
    }
    if(path.empty())
    {
        error = "No source file known for script type " + type_name;
        return false;
    }
    return true;
}

/**
 * Whether the asset pipeline has imported the script. A build compiles the imported scripts, so one
 * requested before a new file is imported runs without it - and fails on every use of its types.
 * The asset watcher requests a build itself once it has imported a file, and that one includes it.
 */
auto is_script_imported(rtti::context& ctx, const fs::path& absolute) -> bool
{
    const auto key = fs::convert_to_protocol(absolute).generic_string();
    return ctx.get_cached<asset_manager>().find_asset<script>(key).is_valid();
}

/// The build this tool requested: now, after the asset pipeline imports the new files, or none (the asset
/// watcher still rebuilds the scripts it imports).
auto describe_build(bool recompile, bool requested_now) -> const char*
{
    if(!recompile)
    {
        return "not_requested";
    }
    return requested_now ? "now" : "after_import";
}

/**
 * @brief Script sources written here that no finished build has compiled yet.
 *
 * Builds this tool does not start (recompile:false, or the asset watcher's own rebuild) can end
 * up compiling the edit later. So "no build pending" alone does not mean the edit is built: the
 * wait also needs the last build to have compiled these.
 */
struct unbuilt_sources
{
    std::mutex mutex;
    /// Normalized path, the comparison key -> the path as written, which the existence check needs:
    /// the normalized one is lowercased and names no file on a case-sensitive filesystem.
    std::map<std::string, fs::path> paths;
};

auto get_unbuilt_sources() -> unbuilt_sources&
{
    static unbuilt_sources sources;
    return sources;
}

/// One spelling per file, so a build's list and a written path compare equal.
auto normalize_source_path(const fs::path& path) -> std::string
{
    return to_lower_ascii(path.lexically_normal().generic_string());
}

/// Notes a written source the protocol's library builds: a .cs file under its data folder.
void note_written_source(const fs::path& absolute)
{
    const auto key = fs::convert_to_protocol(absolute).generic_string();
    const auto protocol = fs::extract_protocol(key).string();
    if(absolute.extension() != ex::get_format<script>() || protocol.empty() || !key.starts_with(protocol + ":/data/"))
    {
        return;
    }
    auto& sources = get_unbuilt_sources();
    std::lock_guard<std::mutex> lock(sources.mutex);
    sources.paths.insert_or_assign(normalize_source_path(absolute), absolute);
}

/// Queues a build of each library the scripts at @p keys belong to: the project's, or its editor scripts'.
void queue_builds_of(const std::vector<std::string>& keys)
{
    std::set<std::string> libraries;
    for(const auto& key : keys)
    {
        libraries.insert(script_system::get_script_library(key));
    }
    for(const auto& library : libraries)
    {
        script_system::set_needs_recompile(library, true);
    }
}

/// Drops the noted sources the last builds of the project's libraries compiled, or that no longer exist; whether any
/// are left.
auto has_unbuilt_sources(const std::vector<asset_compiler::script_compilation_result>& builds) -> bool
{
    std::set<std::string> built;
    for(const auto& last : builds)
    {
        for(const auto& file : last.files)
        {
            built.insert(normalize_source_path(file));
        }
    }
    auto& sources = get_unbuilt_sources();
    std::lock_guard<std::mutex> lock(sources.mutex);
    std::erase_if(sources.paths,
                  [&](const auto& source)
                  {
                      fs::error_code ec;
                      return built.contains(source.first) || !fs::exists(source.second, ec);
                  });
    return !sources.paths.empty();
}

/// Whether the API index answered with a failure instead of a listing: it answers in text, failures included.
auto is_api_index_failure(const std::string& answer) -> bool
{
    constexpr std::array<const char*, 5> k_failures{"Scripting is not loaded",
                                                    "The API index failed",
                                                    "No type named",
                                                    "Several types match",
                                                    "Empty query"};
    return std::any_of(k_failures.begin(),
                       k_failures.end(),
                       [&answer](const char* failure)
                       {
                           return starts_with(answer, failure);
                       });
}

/// scripts_invoke's "arguments": numbers, booleans, strings, and number arrays for vector parameters.
auto read_script_arguments(const simdjson::dom::object& args,
                           std::vector<script_system::script_argument>& out,
                           std::string& error) -> bool
{
    simdjson::dom::array list;
    if(args["arguments"].get(list))
    {
        return true;
    }
    for(auto value : list)
    {
        bool flag = false;
        int64_t integer = 0;
        double number = 0.0;
        hpp::string_view text;
        simdjson::dom::array components;
        if(!value.get(flag))
        {
            out.emplace_back(flag);
        }
        else if(!value.get(integer))
        {
            out.emplace_back(integer);
        }
        else if(!value.get(number))
        {
            out.emplace_back(number);
        }
        else if(!value.get(text))
        {
            out.emplace_back(std::string(text));
        }
        else if(!value.get(components))
        {
            std::vector<double> numbers;
            for(auto component : components)
            {
                float component_value = 0.0f;
                if(!parse_number(component, component_value, error))
                {
                    error = "An array argument holds numbers only";
                    return false;
                }
                numbers.push_back(component_value);
            }
            out.emplace_back(std::move(numbers));
        }
        else
        {
            error = "Arguments are numbers, booleans, strings or arrays of numbers";
            return false;
        }
    }
    return true;
}

/// How many ids of the entities carrying a command's script scripts_list_commands names.
constexpr size_t k_command_entity_ids = 8;

/// The entities of a scene that carry one script type.
struct script_type_entities
{
    size_t count{};
    std::vector<std::string> first_ids;
};

/// The entities of @p scn that carry each script type, by the type's full name.
auto collect_script_entities(scene& scn) -> std::unordered_map<std::string, script_type_entities>
{
    std::unordered_map<std::string, script_type_entities> by_type;
    auto& registry = *scn.registry;
    for(const auto entity : registry.view<script_component>())
    {
        std::set<std::string> counted;
        for(const auto& script : registry.get<script_component>(entity).get_script_components())
        {
            const auto obj = script.pinned ? script.pinned->get_object() : dotnet::object{};
            if(!obj.valid())
            {
                continue;
            }
            auto type_name = obj.get_type().get_fullname();
            if(!counted.insert(type_name).second)
            {
                continue;
            }
            auto& entities = by_type[type_name];
            ++entities.count;
            if(entities.first_ids.size() < k_command_entity_ids)
            {
                entities.first_ids.push_back(entity_id_string(entt::handle(registry, entity)));
            }
        }
    }
    return by_type;
}

/// The name a condition's effect or a help box's type has in the JSON of scripts_list_types.
auto condition_effect_name(script_member_presentation::condition_effect effect) -> const char*
{
    using condition_effect = script_member_presentation::condition_effect;
    switch(effect)
    {
        case condition_effect::show:
            return "show";
        case condition_effect::hide:
            return "hide";
        case condition_effect::enable:
            return "enable";
        case condition_effect::disable:
            return "disable";
    }
    return "show";
}

auto message_type_name(script_member_presentation::message_type type) -> const char*
{
    using message_type = script_member_presentation::message_type;
    switch(type)
    {
        case message_type::none:
            return "none";
        case message_type::info:
            return "info";
        case message_type::warning:
            return "warning";
        case message_type::error:
            return "error";
    }
    return "info";
}

/// What the attributes of one member ask of its Inspector row, only what differs from a plain row.
auto script_member_presentation_to_json(const script_member_presentation& member) -> std::string
{
    std::vector<std::string> fields;
    if(member.order != 0)
    {
        fields.push_back(fmt::format(R"("order":{})", member.order));
    }
    if(member.is_flags_enum)
    {
        fields.emplace_back(R"("flags":true)");
    }
    if(!member.label.empty())
    {
        fields.push_back(R"("label":)" + make_json_string(member.label));
    }
    if(!member.tooltip.empty())
    {
        fields.push_back(R"("tooltip":)" + make_json_string(member.tooltip));
    }
    if(!member.headers.empty())
    {
        fields.push_back(R"("headers":)" + strings_to_json_array(member.headers));
    }
    if(member.space > 0.0f)
    {
        fields.push_back(fmt::format(R"("space":{})", member.space));
    }
    if(member.min)
    {
        fields.push_back(fmt::format(R"("min":{})", *member.min));
    }
    if(member.max)
    {
        fields.push_back(fmt::format(R"("max":{})", *member.max));
    }
    if(member.step)
    {
        fields.push_back(fmt::format(R"("step":{})", *member.step));
    }
    if(member.is_read_only)
    {
        fields.emplace_back(R"("read_only":true)");
    }
    if(member.is_delayed)
    {
        fields.emplace_back(R"("delayed":true)");
    }
    if(member.is_foldable)
    {
        fields.emplace_back(R"("foldable":true)");
    }
    if(member.text_area_min_lines > 0)
    {
        fields.push_back(fmt::format(R"("text_area":{{"min_lines":{},"max_lines":{}}})",
                                     member.text_area_min_lines,
                                     member.text_area_max_lines));
    }
    if(!member.shows_alpha || member.is_hdr)
    {
        fields.push_back(fmt::format(R"("color":{{"alpha":{},"hdr":{}}})",
                                     bool_to_json(member.shows_alpha),
                                     bool_to_json(member.is_hdr)));
    }
    if(!member.help_boxes.empty())
    {
        std::vector<std::string> boxes;
        for(const auto& box : member.help_boxes)
        {
            boxes.push_back(fmt::format(R"({{"type":"{}","text":{}}})",
                                        message_type_name(box.type),
                                        make_json_string(box.text)));
        }
        fields.push_back(fmt::format(R"("help":[{}])", fmt::join(boxes, ",")));
    }
    if(!member.conditions.empty())
    {
        std::vector<std::string> conditions;
        for(const auto& condition : member.conditions)
        {
            conditions.push_back(fmt::format(R"({{"effect":"{}","member":{},"values":[{}]}})",
                                             condition_effect_name(condition.effect),
                                             make_json_string(condition.member),
                                             fmt::join(condition.values, ",")));
        }
        fields.push_back(fmt::format(R"("conditions":[{}])", fmt::join(conditions, ",")));
    }
    return fmt::format("{{{}}}", fmt::join(fields, ","));
}

/// The members of a script type whose attributes change their Inspector rows, by name. A [Hide] member has no row
/// and is left out, as is one whose attributes ask for nothing the editor follows.
auto script_members_to_json(const script_type_presentation& presentation) -> std::string
{
    std::vector<std::string> names;
    names.reserve(presentation.members.size());
    for(const auto& entry : presentation.members)
    {
        if(!entry.second.is_hidden)
        {
            names.push_back(entry.first);
        }
    }
    std::sort(names.begin(), names.end());
    std::vector<std::string> entries;
    for(const auto& name : names)
    {
        const auto member = script_member_presentation_to_json(presentation.find(name));
        if(member != "{}")
        {
            entries.push_back(make_json_string(name) + ":" + member);
        }
    }
    return fmt::format("{{{}}}", fmt::join(entries, ","));
}

/// One entry of scripts_list_commands.
auto script_command_to_json(const script_commands::command& cmd,
                            const std::unordered_map<std::string, script_type_entities>& entities) -> std::string
{
    const bool is_menu_item = cmd.kind == script_system::script_command_kind::menu_item;
    std::string json = fmt::format(R"({{"command":{},"kind":"{}","label":{},"type_name":{},"method":{})",
                                   make_json_string(cmd.id),
                                   is_menu_item ? "menu_item" : "context_menu",
                                   make_json_string(cmd.label),
                                   make_json_string(cmd.type_name),
                                   make_json_string(cmd.method));
    if(is_menu_item)
    {
        json += fmt::format(R"(,"path":{},"takes_selection":{},"priority":{})",
                            make_json_string(cmd.path),
                            bool_to_json(cmd.takes_selection),
                            cmd.priority);
    }
    else
    {
        const auto found = entities.find(cmd.type_name);
        const auto none = script_type_entities{};
        const auto& carrying = found != entities.end() ? found->second : none;
        if(!cmd.member.empty())
        {
            json += R"(,"field":)" + make_json_string(cmd.member);
        }
        json += fmt::format(R"(,"show_as_button":{},"entity_count":{},"entity_ids":{})",
                            bool_to_json(cmd.show_as_button),
                            carrying.count,
                            strings_to_json_array(carrying.first_ids));
    }
    return json + R"(,"summary":)" + make_json_string(cmd.summary) + "}";
}

} // namespace

auto script_command_result_to_json(const script_commands::command& cmd, const script_commands::run_result& result)
    -> std::string
{
    std::string json = fmt::format(R"({{"command":{},"ran":{},"results":[)", make_json_string(cmd.id), bool_to_json(result.is_run));
    for(size_t index = 0; index < result.results.size(); ++index)
    {
        json += (index == 0 ? "" : ",") + result.results[index];
    }
    json += fmt::format(R"(],"undo_step":{},"created":{},"destroyed":{},"changed":{})",
                        bool_to_json(result.made_undo_step),
                        result.created,
                        result.destroyed,
                        result.changed);
    if(!result.error.empty())
    {
        json += R"(,"error":)" + make_json_string(result.error);
    }
    if(!result.error_file.empty())
    {
        json += fmt::format(R"(,"file":{},"line":{})", make_json_string(result.error_file), result.error_line);
    }
    if(!result.missed.empty())
    {
        json += R"(,"missed":)" + strings_to_json_array(result.missed);
    }
    return json + temporary_field(result.is_temporary) + "}";
}

void register_script_tools(mcp_tool_registry& registry)
{
    registry.add(
        {.name = "scripts_list_types",
         .description =
             "List the C# ScriptComponent type full names - project and engine - that "
             "scene_add_components_batch adds as component Script with that type_name. With details true each "
             "entry is {type_name, hooks, commands, members}: hooks names the editor hooks the type overrides "
             "(OnDrawGizmos and OnDrawGizmosSelected, which the editor calls in every frame, and OnValidate, which it "
             "calls after the script's values change); commands names its [ContextMenu] commands and the "
             "[ContextMenuItem] items of its fields, which scripts_run_command runs; members maps each field or "
             "property whose attributes change its Inspector row to what they ask for (order, flags, label, "
             "tooltip, headers, space, min, max, step, read_only, delayed, foldable, text_area, color, help, "
             "conditions); a [Hide] member has no row and is not listed. editor names the C# custom editor that draws "
             "the type's Inspector block (inspector_get_layout reads what it draws), and drawers maps each member a C# "
             "property drawer draws, or whose elements it draws, to the drawer's type; both are left out when there "
             "are none.",
         .input_schema_json = R"({"type":"object","properties":{"details":{"type":"boolean"}}})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             if(!ctx.has<script_system>())
             {
                 return {.text = "Script system unavailable", .is_error = true};
             }
             bool details = false;
             read_bool(args, "details", details);
             const auto& scripts = ctx.get_cached<script_system>();
             const auto& types = scripts.get_all_scriptable_components();
             std::vector<std::string> entries;
             entries.reserve(types.size());
             for(const auto& type : types)
             {
                 if(!details)
                 {
                     entries.push_back(type.get_fullname());
                     continue;
                 }
                 const int hooks = scripts.get_authoring_hooks(type);
                 std::vector<std::string> hook_names;
                 if((hooks & script_system::authoring_hook::draw_gizmos) != 0)
                 {
                     hook_names.emplace_back("OnDrawGizmos");
                 }
                 if((hooks & script_system::authoring_hook::draw_gizmos_selected) != 0)
                 {
                     hook_names.emplace_back("OnDrawGizmosSelected");
                 }
                 if((hooks & script_system::authoring_hook::validate) != 0)
                 {
                     hook_names.emplace_back("OnValidate");
                 }
                 std::vector<std::string> command_names;
                 for(const auto& cmd : script_commands::get_commands(ctx))
                 {
                     if(cmd.kind == script_system::script_command_kind::context_menu && cmd.type.equals(type))
                     {
                         command_names.push_back(cmd.id);
                     }
                 }
                 std::string editor_json;
                 if(ctx.has<editor_script_system>())
                 {
                     auto& custom_editors = ctx.get_cached<editor_script_system>().get_custom_editors();
                     const auto editor_name = custom_editors.get_editor_name(type);
                     if(!editor_name.empty())
                     {
                         editor_json += R"(,"editor":)" + make_json_string(editor_name);
                     }
                     std::vector<std::string> drawers;
                     for(const auto& [member, drawer] : custom_editors.get_member_drawer_names(type))
                     {
                         drawers.push_back(make_json_string(member) + ":" + make_json_string(drawer));
                     }
                     if(!drawers.empty())
                     {
                         editor_json += fmt::format(R"(,"drawers":{{{}}})", fmt::join(drawers, ","));
                     }
                 }
                 entries.push_back(fmt::format(R"({{"type_name":{},"hooks":{},"commands":{},"members":{}{}}})",
                                               make_json_string(type.get_fullname()),
                                               strings_to_json_array(hook_names),
                                               strings_to_json_array(command_names),
                                               script_members_to_json(get_script_type_presentation(ctx, type)),
                                               editor_json));
             }
             if(!details)
             {
                 return {.text = strings_to_json_array(entries), .is_error = false};
             }
             std::string text = "[";
             for(size_t index = 0; index < entries.size(); ++index)
             {
                 text += index == 0 ? "" : ",";
                 text += entries[index];
             }
             return {.text = text + "]", .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "scripts_api_search",
         .description =
             "Search the C# scripting API - engine and project types - by words in type and member names "
             "and their documentation (all words must match; 'camera screen ray', 'entity pool'). Returns "
             "one line per result: Type.Member: C# signature -- summary. Use before writing gameplay code "
             "to find what exists; scripts_api_get lists a whole type. Optional limit (default 20).",
         .input_schema_json =
             R"json({"type":"object","properties":{"query":{"type":"string"},"limit":{"type":"integer","minimum":1,"maximum":200}},"required":["query"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             if(!ctx.has<script_system>())
             {
                 return {.text = "Script system unavailable", .is_error = true};
             }
             std::string query;
             if(!read_string(args, "query", query) || query.empty())
             {
                 return {.text = "Missing query", .is_error = true};
             }
             const auto limit = static_cast<int>(read_int64_or(args, "limit", 0));
             auto found = ctx.get_cached<script_system>().search_api(query, limit);
             const bool failed = is_api_index_failure(found);
             return {.text = std::move(found), .is_error = failed};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "scripts_api_get",
         .description =
             "Describe one C# scripting API type (engine or project): its declaration, base type and "
             "summary, then every public constructor, property, field, event and method with its C# "
             "signature and summary. type: full name (Unravel.Core.CameraComponent) or short name.",
         .input_schema_json =
             R"json({"type":"object","properties":{"type":{"type":"string"}},"required":["type"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             if(!ctx.has<script_system>())
             {
                 return {.text = "Script system unavailable", .is_error = true};
             }
             std::string type_name;
             if(!read_string(args, "type", type_name) || type_name.empty())
             {
                 return {.text = "Missing type", .is_error = true};
             }
             auto described = ctx.get_cached<script_system>().describe_api_type(type_name);
             const bool failed = is_api_index_failure(described);
             return {.text = std::move(described), .is_error = failed};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "scripts_invoke",
         .description =
             "Call a public method of a running script (play mode) and return its result as JSON: a "
             "repeatable way to trigger gameplay, e.g. a spell's TryCast at an exact world point instead "
             "of clicking the screen. Identify the script by entity_id, type_name (full or short name) "
             "and optional script_index. arguments convert to the parameter types: numbers, booleans, "
             "strings, enum names, and number arrays for Vector2/3/4, Color or Quaternion; missing "
             "trailing arguments take their defaults.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string"},"type_name":{"type":"string"},"script_index":{"type":"integer","minimum":0},"method":{"type":"string"},"arguments":{"type":"array","items":{"anyOf":[{"type":"number"},{"type":"boolean"},{"type":"string"},{"type":"array","items":{"type":"number"}}]}}},"required":["entity_id","type_name","method"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             if(!ctx.has<script_system>() || !ctx.has<play_mode>() || !ctx.get_cached<play_mode>().is_simulation_running())
             {
                 return {.text = "Scripts run in play mode only (play_set_active)", .is_error = true};
             }
             scene* scn = nullptr;
             std::string error;
             std::string entity_id;
             std::string method;
             script_selector selector;
             std::vector<script_system::script_argument> arguments;
             if(!require_active_scene(ctx, scn, error) || !read_script_selector(args, selector, error) ||
                !read_script_arguments(args, arguments, error))
             {
                 return {.text = error, .is_error = true};
             }
             if(!read_string(args, "entity_id", entity_id) || !read_string(args, "method", method) ||
                selector.type.empty() || method.empty())
             {
                 return {.text = "Needs entity_id, type_name and method", .is_error = true};
             }
             auto entity = resolve_entity(*scn, entity_id, error);
             if(!entity)
             {
                 return {.text = error, .is_error = true};
             }
             const auto position = find_script_position(entity, selector);
             if(!position)
             {
                 return {.text = "No such script on the entity; it has " + scripts_summary_json(entity),
                         .is_error = true};
             }
             const auto& script = entity.get<script_component>().get_script_components()[position->index];
             auto result =
                 ctx.get_cached<script_system>().invoke_script_method(script.pinned->get_object(), method, arguments);
             const bool failed = starts_with(result, R"({"error")");
             return {.text = std::move(result), .is_error = failed};
         },
         .mutates_scene = false});

    registry.add(
        {.name = "scripts_list_commands",
         .description =
             "List the editor commands the project's and the engine's scripts declare: [ContextMenu] methods of script "
             "components and the methods [ContextMenuItem] items of their fields name, which run on entities carrying "
             "the script, and [MenuItem] static methods, which sit in the menu bar and may take the selected entities. "
             "Each entry: command (the name scripts_run_command takes), kind (context_menu or menu_item), label, "
             "field (the field whose Inspector row lists a [ContextMenuItem] item), path (menu items), type_name, "
             "method, takes_selection, "
             "show_as_button, priority, summary, and for a context menu entity_count with the first entity_ids of the "
             "scene being edited (or the running game) that carry its script. Optional type_name (full or short name) "
             "or entity_id keeps the commands of that script type or of that entity's scripts. warnings names methods "
             "marked as commands that do not have a command's shape; refusal says why commands cannot run now.",
         .input_schema_json =
             R"json({"type":"object","properties":{"type_name":{"type":"string"},"entity_id":{"type":"string"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             if(!ctx.has<script_system>())
             {
                 return {.text = "Script system unavailable", .is_error = true};
             }
             std::string type_filter;
             std::string entity_id;
             read_string(args, "type_name", type_filter);
             read_string(args, "entity_id", entity_id);
             scene* scn = nullptr;
             std::string error;
             if(!require_active_scene(ctx, scn, error))
             {
                 return {.text = error, .is_error = true};
             }
             entt::handle only_entity;
             if(!entity_id.empty())
             {
                 only_entity = resolve_entity(*scn, entity_id, error);
                 if(!only_entity)
                 {
                     return {.text = error, .is_error = true};
                 }
             }
             const auto scene_entities = collect_script_entities(*scn);
             std::vector<std::string> entries;
             for(const auto& cmd : script_commands::get_commands(ctx))
             {
                 const bool is_context_menu = cmd.kind == script_system::script_command_kind::context_menu;
                 if(!type_filter.empty() && cmd.type_name != type_filter && !ends_with_ci(cmd.type_name, "." + type_filter))
                 {
                     continue;
                 }
                 if(only_entity &&
                    (!is_context_menu || script_commands::find_context_menu_targets(cmd, {only_entity}).empty()))
                 {
                     continue;
                 }
                 entries.push_back(script_command_to_json(cmd, scene_entities));
             }
             const auto& listed = ctx.get_cached<script_system>().get_script_commands();
             const auto refusal = script_commands::get_refusal(ctx);
             std::string text = R"({"commands":[)";
             for(size_t index = 0; index < entries.size(); ++index)
             {
                 text += (index == 0 ? "" : ",") + entries[index];
             }
             text += R"(],"warnings":)" + strings_to_json_array(listed.warnings);
             if(!refusal.empty())
             {
                 text += R"(,"refusal":)" + make_json_string(refusal);
             }
             return {.text = text + "}", .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "scripts_run_command",
         .description =
             "Run an editor command the scripts declare (scripts_list_commands): command is its name (Type.Method) or a "
             "menu item's path. A context menu command runs on each script of its type on entity_ids, or on the "
             "selected entities when entity_ids is left out; a menu item that takes the selection gets entity_ids, or "
             "the selection. In edit mode what the command changes in the scene is one undo step named after it "
             "(edit_undo takes it back); a command that changes nothing makes no step and leaves the scene saved. "
             "Returns results (each call's return value), the counts of entities created, destroyed and changed, and "
             "error with the script file and line when it threw; what ran before an exception stays changed. "
             "check_whole_scene (a developer check) saves every entity before and after and lists in missed what the "
             "undo step could not put back. Refused while the scripts build or play starts." +
                 std::string(k_play_edit_note),
         .input_schema_json =
             R"json({"type":"object","properties":{"command":{"type":"string"},"entity_ids":{"type":"array","items":{"type":"string"}},"check_whole_scene":{"type":"boolean"}},"required":["command"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string name;
             if(!read_string(args, "command", name) || name.empty())
             {
                 return {.text = "Missing command", .is_error = true};
             }
             scene* scn = nullptr;
             bool is_temporary = false;
             std::string error;
             if(!require_live_scene(ctx, scn, is_temporary, error))
             {
                 return {.text = error, .is_error = true};
             }
             const auto* cmd = script_commands::find_command(ctx, name);
             if(cmd == nullptr)
             {
                 return {.text = "No command named " + name +
                                 " in the loaded scripts; scripts_list_commands lists them.",
                         .is_error = true};
             }
             std::vector<entt::handle> targets;
             simdjson::dom::array ids;
             if(!args["entity_ids"].get(ids))
             {
                 if(!read_entity_ids(args, *scn, targets, error))
                 {
                     return {.text = error, .is_error = true};
                 }
             }
             else
             {
                 targets = ctx.get_cached<editing_manager>().try_get_selections_as_copy<entt::handle>();
             }
             bool check_whole_scene = false;
             read_bool(args, "check_whole_scene", check_whole_scene);
             const auto result = script_commands::run(ctx, *cmd, targets, check_whole_scene);
             return {.text = script_command_result_to_json(*cmd, result), .is_error = !result.error.empty()};
         },
         .mutates_scene = true});

    registry.add(
        {.name = "scripts_get_compile_status",
         .description =
             "Whether the project's scripts are building, and the last build's errors and warnings with file, "
             "line and message. wait:true first waits for a queued or running build to finish and, when it "
             "succeeds, for the editor to load it - new script types can be attached once it returns - up to "
             "wait_ms (default 60000). Call it after scripts_set_sources_batch; play mode will not start while "
             "has_errors is true.",
         .input_schema_json =
             R"json({"type":"object","properties":{"wait":{"type":"boolean"},"wait_ms":{"type":"integer","minimum":0,"maximum":300000}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             constexpr int64_t k_default_wait_ms = 60000;
             constexpr int64_t k_max_wait_ms = 300000;
             constexpr auto k_poll_interval = std::chrono::milliseconds(100);
             constexpr const char* k_protocol = "app";
             constexpr const char* k_editor_library = asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY;

             auto& mcp = ctx.get_cached<mcp_manager>();
             bool wait = false;
             read_bool(args, "wait", wait);
             const auto timeout = read_timeout_ms(args, k_default_wait_ms, k_max_wait_ms, "wait_ms");

             struct build_state
             {
                 bool pending{false};
                 bool has_errors{false};
                 std::vector<asset_compiler::script_compilation_result> editor_builds;
             };
             auto query = [&]() -> hpp::optional<build_state>
             {
                 return mcp.invoke_on_main(
                     [&ctx]() -> build_state
                     {
                         if(!ctx.has<script_system>())
                         {
                             return {};
                         }
                         const auto& scripts = ctx.get_cached<script_system>();
                         const bool pending =
                             scripts.is_build_pending(k_protocol) || editor_script_system::is_build_pending(scripts) ||
                             has_unbuilt_sources({asset_compiler::get_last_script_compilation(k_protocol),
                                                  asset_compiler::get_last_script_compilation(k_editor_library)});
                         return {.pending = pending,
                                 .has_errors =
                                     scripts.has_compilation_errors() || editor_script_system::has_compilation_errors(ctx),
                                 .editor_builds = editor_script_system::get_last_builds(ctx)};
                     });
             };

             auto state = query();
             const auto deadline = std::chrono::steady_clock::now() + timeout;
             // A main thread busy loading the new build misses a query: a reason to keep waiting, not to fail.
             while(wait && (!state || state->pending) && std::chrono::steady_clock::now() < deadline &&
                   mcp.sleep_unless_stopping(k_poll_interval))
             {
                 state = query();
             }
             if(!state)
             {
                 return {.text = "Timed out reaching the editor main thread", .is_error = true};
             }

             auto diagnostics_json = [](const std::vector<asset_compiler::script_compilation_entry>& entries)
             {
                 std::string json = "[";
                 bool first = true;
                 for(const auto& entry : entries)
                 {
                     if(!first)
                     {
                         json += ",";
                     }
                     first = false;
                     json += fmt::format(R"({{"key":{},"file":{},"line":{},"message":{}}})",
                                         make_json_string(fs::convert_to_protocol(entry.file).generic_string()),
                                         make_json_string(entry.file),
                                         entry.line,
                                         make_json_string(entry.msg));
                 }
                 json += "]";
                 return json;
             };

             // The editor's libraries build on their own: the diagnostics of those that count for this project join
             // the game's.
             auto last = asset_compiler::get_last_script_compilation(k_protocol);
             for(const auto& editor_last : state->editor_builds)
             {
                 last.has_run = true;
                 last.succeeded = last.succeeded && editor_last.succeeded;
                 last.errors.insert(last.errors.end(), editor_last.errors.begin(), editor_last.errors.end());
                 last.warnings.insert(last.warnings.end(), editor_last.warnings.begin(), editor_last.warnings.end());
             }
             return {.text = fmt::format(
                         R"({{"building":{},"has_errors":{},"last_build":{{"ran":{},"succeeded":{},"errors":{},"warnings":{}}}{}}})",
                         bool_to_json(state->pending),
                         bool_to_json(state->has_errors),
                         bool_to_json(last.has_run),
                         bool_to_json(last.succeeded),
                         diagnostics_json(last.errors),
                         diagnostics_json(last.warnings),
                         state->pending ? R"(,"note":"A build is still queued or running; pass wait:true to wait for it.")"
                                        : ""),
                     .is_error = false};
         },
         .mutates_scene = false,
         .requires_main_thread = false,
         .effect = tool_effect::read_only,
         .former_arguments = {{"timeout_ms", "wait_ms"}}});

    registry.add(
        {.name = "scripts_get_source",
         .description =
             "Read C# source for a script: key (an app:/, engine:/ or editor:/ .cs - the editor's samples of custom "
             "editors, drawers and windows are under editor:/data/scripts/samples/ - or a path relative to "
             "app:/data), or entity_id + type_name (full or short C# name).",
         .input_schema_json =
             R"json({"type":"object","properties":{"path":{"type":"string"},"key":{"type":"string"},"entity_id":{"type":"string"},"type_name":{"type":"string"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string path;
             std::string key;
             read_string(args, "path", path);
             read_string(args, "key", key);
             if(path.empty() && !key.empty())
             {
                 path = key;
             }

             std::string type_name;
             read_string(args, "type_name", type_name);
             std::string entity_id;
             read_string(args, "entity_id", entity_id);

             std::string error;
             if(path.empty())
             {
                 if(entity_id.empty() || type_name.empty())
                 {
                     return {.text = "Provide path/key, or entity_id + type_name", .is_error = true};
                 }
                 if(!script_source_of(ctx, entity_id, type_name, path, error))
                 {
                     return {.text = error, .is_error = true};
                 }
             }
             std::string source_key;
             if(!to_readable_file_key(path, ex::get_suported_formats<script>(), source_key, error))
             {
                 return {.text = error, .is_error = true};
             }
             const auto absolute = fs::absolute(fs::resolve_protocol(source_key));
             std::string code;
             if(!asset_actions::read_text_file(absolute, code, &error))
             {
                 return {.text = error, .is_error = true};
             }
             return {.text = fmt::format(R"({{"key":{},"bytes":{},"code":{}}})",
                                         make_json_string(source_key),
                                         code.size(),
                                         make_json_string(code)),
                     .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "scripts_set_sources_batch",
         .description =
             "Write C# source files in the project (batch, atomic writes). Each item: code, plus key "
             "(app:/data/... or a path relative to app:/data; .cs is added) or entity_id + type_name. "
             "Optional recompile (default true, once for batch). "
             "A batch that adds a new file builds once the asset pipeline has imported it (build: "
             "after_import); scripts_get_compile_status wait:true waits for that build.",
         .input_schema_json =
             R"json({"type":"object","properties":{"items":{"type":"array","minItems":1,"items":{"type":"object","properties":{"code":{"type":"string"},"path":{"type":"string"},"key":{"type":"string"},"entity_id":{"type":"string"},"type_name":{"type":"string"}},"required":["code"]}},"recompile":{"type":"boolean","default":true}},"required":["items"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             if(!require_not_play_mode(ctx, error))
             {
                 return {.text = error, .is_error = true};
             }
             simdjson::dom::array items_arr;
             if(!read_required_array(args, "items", items_arr, error))
             {
                 return {.text = error, .is_error = true};
             }
             bool recompile = true;
             read_bool(args, "recompile", recompile);
             std::string results = "[";
             bool first = true;
             size_t ok_count = 0;
             size_t requested = 0;
             const std::string protocol = k_script_protocol;
             std::vector<std::string> written_keys;
             bool all_imported = true;
             for(auto el : items_arr)
             {
                 ++requested;
                 simdjson::dom::object obj;
                 if(!read_object(el, obj, error))
                 {
                     return {.text = error, .is_error = true};
                 }
                 if(!first)
                 {
                     results += ",";
                 }
                 first = false;
                 std::string code;
                 if(!read_string(obj, "code", code))
                 {
                     results += R"({"ok":false,"error":"Missing code"})";
                     continue;
                 }
                 std::string path;
                 std::string key;
                 read_string(obj, "path", path);
                 read_string(obj, "key", key);
                 if(path.empty() && !key.empty())
                 {
                     path = key;
                 }
                 std::string type_name;
                 std::string entity_id;
                 read_string(obj, "type_name", type_name);
                 read_string(obj, "entity_id", entity_id);
                 const auto fail = [&](const std::string& message)
                 {
                     results += fmt::format(R"({{"ok":false,"error":{}}})", make_json_string(message));
                 };
                 if(path.empty())
                 {
                     if(entity_id.empty() || type_name.empty())
                     {
                         fail("Provide path/key, or entity_id + type_name");
                         continue;
                     }
                     if(!script_source_of(ctx, entity_id, type_name, path, error))
                     {
                         fail(error);
                         continue;
                     }
                 }
                 std::string source_key;
                 if(!to_project_data_file_key(ctx, path, ex::get_suported_formats<script>(), source_key, error))
                 {
                     fail(error);
                     continue;
                 }
                 const auto absolute = fs::absolute(fs::resolve_protocol(source_key));
                 if(!asset_actions::write_text_file(absolute, code, &error))
                 {
                     fail(error);
                     continue;
                 }
                 note_written_source(absolute);
                 written_keys.push_back(source_key);
                 all_imported &= is_script_imported(ctx, absolute);
                 ++ok_count;
                 results += fmt::format(R"({{"ok":true,"key":{},"bytes":{}}})", make_json_string(source_key), code.size());
             }
             results += "]";
             const bool build_now = recompile && ok_count > 0 && !protocol.empty() && all_imported;
             if(build_now)
             {
                 queue_builds_of(written_keys);
             }
             return {.text = fmt::format(R"({{"results":{},"count":{},"requested":{},"recompile":{},"build":"{}","protocol":{}}})",
                                         results,
                                         ok_count,
                                         requested,
                                         recompile ? "true" : "false",
                                         describe_build(recompile, build_now),
                                         make_json_string(protocol)),
                     .is_error = ok_count == 0 && requested > 0};
         },
         .mutates_scene = false,
         .effect = tool_effect::destructive,
         .idempotent = true,
         .writes_project_files = true});

    registry.add(
        {.name = "scripts_create_batch",
         .description =
             "Create C# script component files from the engine's template. Each item: name, optional folder "
             "(app:/data/... or a path relative to app:/data; default app:/data/scripts). Optional recompile "
             "(default true, once). New files build once the asset pipeline has imported them (build: "
             "after_import); scripts_get_compile_status wait:true waits for that build.",
         .input_schema_json =
             R"json({"type":"object","properties":{"items":{"type":"array","minItems":1,"items":{"type":"object","properties":{"name":{"type":"string"},"folder":{"type":"string"}},"required":["name"]}},"recompile":{"type":"boolean","default":true}},"required":["items"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             if(!require_not_play_mode(ctx, error) || !require_open_project(ctx, error))
             {
                 return {.text = error, .is_error = true};
             }
             simdjson::dom::array items_arr;
             if(!read_required_array(args, "items", items_arr, error))
             {
                 return {.text = error, .is_error = true};
             }
             bool recompile = true;
             read_bool(args, "recompile", recompile);
std::string results = "[";
             bool first = true;
             size_t ok_count = 0;
             size_t requested = 0;
             const std::string protocol = k_script_protocol;
             std::vector<std::string> written_keys;
             bool all_imported = true;
             for(auto el : items_arr)
             {
                 ++requested;
                 simdjson::dom::object obj;
                 if(!read_object(el, obj, error))
                 {
                     return {.text = error, .is_error = true};
                 }
                 if(!first)
                 {
                     results += ",";
                 }
                 first = false;
                 std::string name;
                 if(!read_string(obj, "name", name) || name.empty())
                 {
                     results += R"({"ok":false,"error":"Missing name"})";
                     continue;
                 }
                 const auto extension = ex::get_format<script>();
                 if(name.size() > extension.size() && ends_with_ci(name, extension))
                 {
                     name.resize(name.size() - extension.size());
                 }
                 if(!asset_actions::is_valid_csharp_identifier(name))
                 {
                     results += R"({"ok":false,"error":"name must be a valid C# identifier"})";
                     continue;
                 }
                 std::string folder = k_default_script_folder;
                 read_string(obj, "folder", folder);
                 std::string folder_key;
                 if(!to_project_data_key(ctx, folder.empty() ? k_default_script_folder : folder, folder_key, error))
                 {
                     results += fmt::format(R"({{"ok":false,"error":{}}})", make_json_string(error));
                     continue;
                 }
                 const auto dir = fs::absolute(fs::resolve_protocol(folder_key));
                 const auto dst = asset_actions::create_new_script(dir, name, &error);
                 if(dst.empty())
                 {
                     results += fmt::format(R"({{"ok":false,"error":{}}})", make_json_string(error));
                     continue;
                 }
                 note_written_source(dst);
                 all_imported &= is_script_imported(ctx, dst);
                 ++ok_count;
                 const auto key = fs::convert_to_protocol(dst).generic_string();
                 written_keys.push_back(key);
                 results += fmt::format(R"({{"ok":true,"path":{},"key":{},"type_name":{}}})",
                                        make_json_string(dst.generic_string()),
                                        make_json_string(key),
                                        make_json_string(dst.stem().string()));
             }
             results += "]";
             const bool build_now = recompile && ok_count > 0 && !protocol.empty() && all_imported;
             if(build_now)
             {
                 queue_builds_of(written_keys);
             }
             return {.text = fmt::format(R"({{"results":{},"count":{},"requested":{},"recompile":{},"build":"{}","protocol":{}}})",
                                         results,
                                         ok_count,
                                         requested,
                                         recompile ? "true" : "false",
                                         describe_build(recompile, build_now),
                                         make_json_string(protocol)),
                     .is_error = ok_count == 0 && requested > 0};
         },
         .mutates_scene = false,
         .writes_project_files = true});

    registry.add(
        {.name = "scripts_set_debug_mode",
         .description = "Build the project's scripts debuggable (debug:true; a C# debugger can attach, scripts run "
                        "slower) or optimized (false), as the header's script mode does. A change recompiles and "
                        "reloads every script: scripts_get_compile_status {wait:true} waits for it. Refused while "
                        "playing; editor_get_status pacing.script_debug_mode shows the mode.",
         .input_schema_json =
             R"({"type":"object","properties":{"debug":{"type":"boolean"}},"required":["debug"]})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             if(!require_not_play_mode(ctx, error))
             {
                 return {.text = error, .is_error = true};
             }
             bool is_debug = false;
             if(!read_bool(args, "debug", is_debug))
             {
                 return {.text = "Missing debug", .is_error = true};
             }
             const bool changed = editor_actions::set_script_debug_mode(is_debug);
             return {.text = fmt::format(R"({{"ok":true,"debug":{},"changed":{}}})",
                                         bool_to_json(script_system::get_script_debug_mode()),
                                         bool_to_json(changed)),
                     .is_error = false};
         },
         .mutates_scene = false,
         .idempotent = true});
}

} // namespace unravel::mcp
