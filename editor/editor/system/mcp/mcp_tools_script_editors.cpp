#include "mcp_component_utils.h"
#include "mcp_meta_properties.h"
#include "mcp_tools_common.h"

#include <editor/editing/script_commands.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspector_script_members.h>
#include <editor/scripting/editor_script_system.h>
#include <engine/scripting/ecs/components/script_component.h>
#include <engine/scripting/ecs/systems/script_system.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace unravel::mcp
{
namespace
{

using widget_kind = custom_editor_widget::kind;
using field_values = std::vector<std::pair<std::string, std::string>>;

auto get_widget_kind_name(widget_kind kind) -> const char*
{
    switch(kind)
    {
        case widget_kind::rows:
            return "row";
        case widget_kind::value:
            return "value";
        case widget_kind::popup:
            return "popup";
        case widget_kind::flags:
            return "flags";
        case widget_kind::range:
            return "range";
        case widget_kind::label:
            return "label";
        case widget_kind::help_box:
            return "help";
        case widget_kind::foldout:
            return "foldout";
        case widget_kind::button:
            return "button";
        case widget_kind::command_button:
            return "command";
        case widget_kind::progress_bar:
            return "progress";
    }
    return "value";
}

auto get_message_type_name(int type) -> const char*
{
    switch(type)
    {
        case 1:
            return "info";
        case 2:
            return "warning";
        case 3:
            return "error";
        default:
            return "none";
    }
}

/// @p value as JSON, or null when MCP cannot express it.
auto any_to_json(rtti::context& ctx, const entt::meta_any& value) -> std::string
{
    if(!value)
    {
        return "null";
    }
    entt::meta_any copy = value;
    const auto json = meta_value_to_json(ctx, copy);
    return json ? *json : std::string("null");
}

/// The bound @p bound as the JSON field @p name; empty when there is none or JSON cannot write it (an infinity).
template<typename T>
auto bound_to_json(const char* name, const hpp::optional<T>& bound) -> std::string
{
    if(!bound || !std::isfinite(*bound))
    {
        return {};
    }
    return fmt::format(R"(,"{}":{})", name, *bound);
}

/// The bounds a widget shows, as JSON fields.
auto bounds_to_json(const custom_editor_widget& widget) -> std::string
{
    return bound_to_json("min", widget.min) + bound_to_json("max", widget.max);
}

/// One widget other than rows, as a layout lists it.
auto widget_to_json(rtti::context& ctx, const custom_editor_widget& widget) -> std::string
{
    std::string json = fmt::format(R"({{"type":"{}")", get_widget_kind_name(widget.type));
    const bool is_text = widget.type == widget_kind::help_box || widget.type == widget_kind::progress_bar;
    if(!widget.label.empty())
    {
        json += (is_text ? R"(,"text":)" : R"(,"label":)") + make_json_string(widget.label);
    }
    switch(widget.type)
    {
        case widget_kind::value:
            json += R"(,"value":)" + any_to_json(ctx, widget.value) + bounds_to_json(widget);
            break;
        case widget_kind::popup:
        {
            const int index = widget.value.allow_cast<int>() ? widget.value.cast<int>() : -1;
            const bool is_listed = index >= 0 && index < static_cast<int>(widget.options.size());
            json += fmt::format(R"(,"index":{},"value":{},"options":{})",
                                index,
                                is_listed ? make_json_string(widget.options[index]) : std::string("null"),
                                strings_to_json_array(widget.options));
            break;
        }
        case widget_kind::flags:
        {
            const int64_t bits = widget.value.allow_cast<int64_t>() ? widget.value.cast<int64_t>() : 0;
            std::vector<std::string> set;
            const auto count = std::min(widget.options.size(), widget.option_values.size());
            for(size_t i = 0; i < count; ++i)
            {
                const int64_t flag = widget.option_values[i];
                if(flag != 0 && (bits & flag) == flag)
                {
                    set.push_back(widget.options[i]);
                }
            }
            json += fmt::format(R"(,"value":{},"options":{})",
                                strings_to_json_array(set),
                                strings_to_json_array(widget.options));
            break;
        }
        case widget_kind::range:
            json += R"(,"value":)" + any_to_json(ctx, widget.value) + bounds_to_json(widget);
            break;
        case widget_kind::label:
            if(widget.value.allow_cast<std::string>() && !widget.value.cast<std::string>().empty())
            {
                json += R"(,"text":)" + make_json_string(widget.value.cast<std::string>());
            }
            break;
        case widget_kind::help_box:
            json += fmt::format(R"(,"message_type":"{}")", get_message_type_name(widget.message_type));
            break;
        case widget_kind::foldout:
            json += fmt::format(R"(,"open":{})", bool_to_json(widget.is_open));
            break;
        case widget_kind::button:
            json += R"(,"press":)" + make_json_string(widget.press_name);
            break;
        case widget_kind::command_button:
            json += R"(,"press":)" + make_json_string(widget.press_name) + R"(,"method":)" + make_json_string(widget.path);
            json += widget.command.empty() ? std::string(R"(,"missing":true)")
                                           : R"(,"command":)" + make_json_string(widget.command);
            break;
        case widget_kind::progress_bar:
            json += R"(,"value":)" + any_to_json(ctx, widget.value);
            break;
        case widget_kind::rows:
            break;
    }
    if(widget.is_disabled)
    {
        json += R"(,"disabled":true)";
    }
    return json + "}";
}

/// What the rows of one object are listed from: its fields MCP reads, and the C# drawers that draw its members.
struct row_source
{
    rtti::context& ctx;
    const dotnet::object& object;
    const field_values& fields;
    const std::vector<std::pair<std::string, std::string>>& drawers;
};

/// The member a row's path starts at: "waves" of "waves[2].level".
auto get_row_member(const std::string& path) -> std::string
{
    return path.substr(0, path.find_first_of(".["));
}

/// One row of the object: its path, label, value when MCP reads it (a whole member's), its bounds, the C# drawer that
/// draws it, and whether its conditions hide it or keep it from edits now.
auto row_to_json(const row_source& source, const custom_editor_widget& widget, const std::string& path) -> std::string
{
    const auto member_name = get_row_member(path);
    const bool is_member = member_name == path;
    const auto& member = get_script_type_presentation(source.ctx, source.object.get_type()).find(member_name);
    std::string json = R"({"type":"row","path":)" + make_json_string(path);
    if(!widget.label.empty())
    {
        json += R"(,"label":)" + make_json_string(widget.label);
    }
    else if(is_member && !member.label.empty())
    {
        json += R"(,"label":)" + make_json_string(member.label);
    }
    const auto value = std::find_if(source.fields.begin(),
                                    source.fields.end(),
                                    [&path](const auto& field)
                                    {
                                        return field.first == path;
                                    });
    if(value != source.fields.end())
    {
        json += R"(,"value":)" + value->second;
    }
    if(is_member)
    {
        json += bound_to_json("min", member.min) + bound_to_json("max", member.max);
    }
    const auto drawer = std::find_if(source.drawers.begin(),
                                     source.drawers.end(),
                                     [&member_name](const auto& entry)
                                     {
                                         return entry.first == member_name;
                                     });
    if(drawer != source.drawers.end())
    {
        json += R"(,"drawer":)" + make_json_string(drawer->second);
    }
    const auto state = evaluate_script_member_state(member, source.object);
    if(!state.is_shown)
    {
        json += R"(,"hidden":true)";
    }
    else if(member.is_read_only || !state.is_enabled)
    {
        json += R"(,"read_only":true)";
    }
    if(widget.is_disabled)
    {
        json += R"(,"disabled":true)";
    }
    return json + "}";
}

/// The rows a rows widget stands for: one member's or element's, or each field MCP reads but the ones left out.
void append_rows(const row_source& source, const custom_editor_widget& widget, std::vector<std::string>& out)
{
    if(!widget.path.empty())
    {
        out.push_back(row_to_json(source, widget, widget.path));
        return;
    }
    for(const auto& field : source.fields)
    {
        if(std::find(widget.excluded.begin(), widget.excluded.end(), field.first) == widget.excluded.end())
        {
            out.push_back(row_to_json(source, widget, field.first));
        }
    }
}

/// The widgets of @p layout as a JSON array, the rows of @p object listed member by member; @p drawers names the C#
/// drawers that draw its members' rows (a script's: a window's rows draw no drawers).
auto widgets_to_json(rtti::context& ctx,
                     const custom_editor_layout& layout,
                     const dotnet::object& object,
                     const field_values& fields,
                     const std::vector<std::pair<std::string, std::string>>& drawers) -> std::string
{
    const row_source source{ctx, object, fields, drawers};
    std::vector<std::string> entries;
    for(const auto& widget : layout.widgets)
    {
        if(widget.type == widget_kind::rows)
        {
            append_rows(source, widget, entries);
        }
        else
        {
            entries.push_back(widget_to_json(ctx, widget));
        }
    }
    return fmt::format("[{}]", fmt::join(entries, ","));
}

auto fields_to_json(const field_values& fields) -> std::string
{
    std::vector<std::string> entries;
    entries.reserve(fields.size());
    for(const auto& [name, value] : fields)
    {
        entries.push_back(make_json_string(name) + ":" + value);
    }
    return fmt::format("{{{}}}", fmt::join(entries, ","));
}

/// What a layout's code threw, as a JSON field; empty when it returned.
auto failure_to_json(const custom_editor_layout& layout) -> std::string
{
    return layout.failure ? R"(,"error":)" + make_json_string(layout.failure->summary) : std::string{};
}

/// The button or command button of @p layout with the press name @p press; null when it lists none.
auto find_button(const custom_editor_layout& layout, const std::string& press) -> const custom_editor_widget*
{
    const auto found = std::find_if(layout.widgets.begin(),
                                    layout.widgets.end(),
                                    [&press](const custom_editor_widget& widget)
                                    {
                                        return (widget.type == widget_kind::button ||
                                                widget.type == widget_kind::command_button) &&
                                               widget.press_name == press;
                                    });
    return found != layout.widgets.end() ? &*found : nullptr;
}

/// Whether a press clicked nothing because no walk reached a button of its name, the code returning normally: a
/// button inside a closed foldout the editor keeps is reached with the foldouts open.
auto should_retry_with_foldouts_open(const custom_editor_layout& layout) -> bool
{
    return !layout.pressed && !layout.failure && find_button(layout, layout.press) == nullptr;
}

/**
 * @brief Clicks the button @p press names: @p record runs the code once into a layout, and runs it again with the
 *        foldouts open when the first walk did not reach the button. False when @p record failed.
 */
auto press_button(const std::string& press,
                  custom_editor_layout& layout,
                  const std::function<bool(custom_editor_layout&)>& record) -> bool
{
    layout = {};
    layout.press = press;
    if(!record(layout))
    {
        return false;
    }
    if(!should_retry_with_foldouts_open(layout))
    {
        return true;
    }
    layout = {};
    layout.press = press;
    layout.opens_foldouts = true;
    return record(layout);
}

/// Why a press of @p press clicked nothing in @p layout: the code threw, the button is disabled or names no command,
/// or none has the name.
auto describe_missed_press(const custom_editor_layout& layout, const std::string& press, const char* read_tool)
    -> std::string
{
    if(layout.failure)
    {
        return fmt::format("The code threw before it drew the button '{}': {}.", press, layout.failure->summary);
    }
    if(const auto* button = find_button(layout, press); button != nullptr)
    {
        if(button->type == widget_kind::command_button && button->command.empty())
        {
            return fmt::format("The button '{}' runs nothing: its CommandButton names {}, which is no [ContextMenu] "
                               "method of the script.",
                               press,
                               button->path);
        }
        return fmt::format("The button '{}' takes no click now: a disabled scope holds it, or its command cannot "
                           "run now (scripts_list_commands says why).",
                           press);
    }
    return fmt::format("No button is named '{}'. {} lists each button's press name; one inside a foldout shows with "
                       "open_foldouts.",
                       press,
                       read_tool);
}

auto require_editor_scripts(rtti::context& ctx, std::string& error) -> editor_script_system*
{
    if(!ctx.has<editor_script_system>() || !ctx.has<script_system>())
    {
        error = "Editor scripting is not loaded.";
        return nullptr;
    }
    return &ctx.get_cached<editor_script_system>();
}

/// The script of @p entity the arguments select (type_name, script_index), or null with @p error set.
auto find_inspected_script(entt::handle entity, const simdjson::dom::object& args, std::string& error)
    -> const script_component::script_object*
{
    script_selector selector;
    if(!read_script_selector(args, selector, error))
    {
        return nullptr;
    }
    if(selector.type.empty())
    {
        error = "Needs type_name, the script's C# type.";
        return nullptr;
    }
    const auto position = find_script_position(entity, selector);
    if(!position)
    {
        error = "No such script on the entity; it has " + scripts_summary_json(entity);
        return nullptr;
    }
    const auto& script = entity.get<script_component>().get_script_components()[position->index];
    if(!script.pinned || !script.pinned->get_object().valid())
    {
        error = "The script is not loaded: wait for the scripts to build (scripts_get_compile_status with wait).";
        return nullptr;
    }
    return &script;
}

/// The request of a layout of @p script on @p entity: the entity alone, as the Inspector shows one selected entity.
auto make_inspected_request(entt::handle entity, const script_component::script_object& script) -> custom_editor_request
{
    custom_editor_request request;
    request.owner = entity;
    request.script = &script;
    set_edited_targets(request, {entity});
    return request;
}

/// Records the Inspector layout of @p script on @p entity and returns it as JSON.
auto inspector_layout_json(rtti::context& ctx,
                           custom_editor_host& custom_editors,
                           entt::handle entity,
                           const script_component::script_object& script,
                           bool opens_foldouts) -> std::string
{
    custom_editor_layout layout;
    layout.opens_foldouts = opens_foldouts;
    custom_editors.record_layout(ctx, make_inspected_request(entity, script), layout);
    const auto object = script.pinned->get_object();
    const auto fields = script_object_fields_json(ctx, object);
    const auto editor_name = custom_editors.get_editor_name(object.get_type());
    return fmt::format(
        R"({{"entity_id":{},"type_name":{},"custom_editor":{},"widgets":{}{}}})",
        make_json_string(entity_id_string(entity)),
        make_json_string(object.get_type().get_fullname()),
        editor_name.empty() ? std::string("null") : make_json_string(editor_name),
        widgets_to_json(ctx, layout, object, fields, custom_editors.get_member_drawer_names(object.get_type())),
        failure_to_json(layout));
}

/// The window list's entry of @p type_name, or nothing.
auto find_window_info(const editor_window_host& windows, const std::string& type_name)
    -> hpp::optional<editor_window_host::window_info>
{
    for(auto& info : windows.list_windows())
    {
        if(info.type_name == type_name)
        {
            return info;
        }
    }
    return {};
}

/// Records the layout of the window @p type_name into @p layout and returns it as JSON with the window's fields;
/// empty with @p error set when the window cannot be read.
auto window_layout_json(rtti::context& ctx,
                        editor_script_system& editors,
                        const std::string& type_name,
                        custom_editor_layout& layout,
                        std::string& error) -> std::string
{
    std::string widgets_json = "[]";
    std::string fields_json = "{}";
    auto& windows = editors.get_editor_windows();
    const bool is_read = windows.record_layout(ctx,
                                               editors.get_custom_editors(),
                                               type_name,
                                               layout,
                                               [&](const dotnet::object& object)
                                               {
                                                   const auto fields = script_object_fields_json(ctx, object);
                                                   widgets_json = widgets_to_json(ctx, layout, object, fields, {});
                                                   fields_json = fields_to_json(fields);
                                               },
                                               error);
    if(!is_read)
    {
        return {};
    }
    const auto info = find_window_info(windows, type_name);
    return fmt::format(R"({{"type_name":{},"title":{},"open":{},"widgets":{},"fields":{}{}}})",
                       make_json_string(type_name),
                       make_json_string(info ? info->title : type_name),
                       bool_to_json(info && info->is_open),
                       widgets_json,
                       fields_json,
                       failure_to_json(layout));
}

/// The menu items of the editor scripts that the window type @p type_name declares, by path.
auto get_window_menu_paths(rtti::context& ctx, const std::string& type_name) -> std::vector<std::string>
{
    std::vector<std::string> paths;
    for(const auto& cmd : script_commands::get_commands(ctx))
    {
        if(cmd.kind == script_system::script_command_kind::menu_item && cmd.type_name == type_name)
        {
            paths.push_back(cmd.path);
        }
    }
    return paths;
}

constexpr const char* k_press_note =
    " press is a button's press name from the layout: its label, then #2, #3 for later buttons with the same label. A "
    "button inside a closed foldout the editor keeps is found with that foldout open; the foldout stays as it was.";

} // namespace

void register_script_editor_tools(mcp_tool_registry& registry)
{
    registry.add(
        {.name = "inspector_get_layout",
         .description =
             "Read what the Inspector shows for one script of an entity, without the entity being selected or the "
             "panel open. A script whose type has a C# custom editor ([CustomEditor]) runs that editor once, drawing "
             "nothing; any other lists its default rows and the [ContextMenu] commands it shows as buttons (ShowAsButton). Returns custom_editor (its type, or null) and widgets in "
             "order: row (the row of a member or of a list element: path, value when MCP reads the whole member, min "
             "and max from its attributes, drawer when a C# PropertyDrawer draws it, hidden or read_only when its "
             "attributes say so now), value (a field of a value the code passes: label, value, min, max), popup, "
             "flags, range, label, help (text, message_type), foldout (open), button (press: the name "
             "inspector_press_button takes), command (a CommandButton: press, method, and the command "
             "scripts_run_command runs, or missing), progress; disabled marks what takes no edit or click now. "
             "open_foldouts lists the contents of the foldouts the editor keeps as though they were open, changing "
             "nothing. error is what the editor threw, with the widgets made before it.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string"},"type_name":{"type":"string"},"script_index":{"type":"integer","minimum":0},"open_foldouts":{"type":"boolean"}},"required":["entity_id","type_name"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto* editors = require_editor_scripts(ctx, error);
             scene* scn = nullptr;
             if(editors == nullptr || !require_active_scene(ctx, scn, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::string entity_id;
             read_string(args, "entity_id", entity_id);
             auto entity = resolve_entity(*scn, entity_id, error);
             const auto* script = entity ? find_inspected_script(entity, args, error) : nullptr;
             if(script == nullptr)
             {
                 return {.text = error, .is_error = true};
             }
             bool opens_foldouts = false;
             read_bool(args, "open_foldouts", opens_foldouts);
             return {.text = inspector_layout_json(ctx, editors->get_custom_editors(), entity, *script, opens_foldouts),
                     .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "inspector_press_button",
         .description =
             "Click a button of a script's block in the Inspector, as a click there does, without the panel. A "
             "button of a C# custom editor runs the editor's code with that button clicked: in edit mode what it "
             "changes in the scene until the editor returns is one undo step named after the button (edit_undo takes "
             "it back), and OnValidate runs on the script. A command (a CommandButton, or a [ContextMenu] command the "
             "block shows as a button) runs on the entity as scripts_run_command runs it, and returns that run." +
             std::string(k_press_note) +
             " A button returns pressed, undo_step, error when the code threw, and the layout after the click as "
             "inspector_get_layout reads it, null when the click removed the script or the entity." +
             std::string(k_play_edit_note),
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string"},"type_name":{"type":"string"},"script_index":{"type":"integer","minimum":0},"press":{"type":"string"}},"required":["entity_id","type_name","press"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto* editors = require_editor_scripts(ctx, error);
             scene* scn = nullptr;
             bool is_temporary = false;
             if(editors == nullptr || !require_live_scene(ctx, scn, is_temporary, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::string entity_id;
             std::string press;
             read_string(args, "entity_id", entity_id);
             read_string(args, "press", press);
             if(press.empty())
             {
                 return {.text = "Needs press, a button's press name from inspector_get_layout.", .is_error = true};
             }
             auto entity = resolve_entity(*scn, entity_id, error);
             const auto* script = entity ? find_inspected_script(entity, args, error) : nullptr;
             if(script == nullptr)
             {
                 return {.text = error, .is_error = true};
             }
             auto& custom_editors = editors->get_custom_editors();
             const auto request = make_inspected_request(entity, *script);
             custom_editor_layout layout;
             press_button(press,
                          layout,
                          [&](custom_editor_layout& walk)
                          {
                              custom_editors.record_layout(ctx, request, walk);
                              return true;
                          });
             if(!layout.pressed)
             {
                 return {.text = describe_missed_press(layout, press, "inspector_get_layout"), .is_error = true};
             }
             const auto& pressed = layout.widgets[*layout.pressed];
             if(pressed.type == widget_kind::command_button)
             {
                 const auto* cmd = script_commands::find_command(ctx, pressed.command);
                 if(cmd == nullptr)
                 {
                     return {.text = "The command " + pressed.command + " is no longer loaded.", .is_error = true};
                 }
                 const auto result = script_commands::run(ctx, *cmd, {entity});
                 return {.text = script_command_result_to_json(*cmd, result), .is_error = !result.error.empty()};
             }
             // The click may have destroyed the entity, or added or removed scripts on it, which moves them: the
             // script is found again for the layout after it.
             std::string after = "null";
             std::string gone;
             const auto* clicked = entity.valid() ? find_inspected_script(entity, args, gone) : nullptr;
             if(clicked != nullptr)
             {
                 after = inspector_layout_json(ctx, custom_editors, entity, *clicked, false);
             }
             return {.text = fmt::format(R"({{"pressed":{},"undo_step":{}{}{},"layout":{}}})",
                                         make_json_string(press),
                                         bool_to_json(layout.made_undo_step),
                                         failure_to_json(layout),
                                         temporary_field(is_temporary),
                                         after),
                     .is_error = layout.failure.has_value()};
         },
         .mutates_scene = true});

    registry.add(
        {.name = "window_list",
         .description =
             "List the editor windows the loaded editor scripts define (C# classes derived from EditorWindow, in "
             "scripts under a folder named Editor): type_name, title, open, and menu_items, the paths of the "
             "[MenuItem] methods the window type declares, which scripts_run_command runs. A window the project "
             "keeps whose type no loaded script defines now shows with missing true; its fields wait for the type.",
         .input_schema_json = R"({"type":"object","properties":{}})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object&) -> tool_result
         {
             std::string error;
             auto* editors = require_editor_scripts(ctx, error);
             if(editors == nullptr)
             {
                 return {.text = error, .is_error = true};
             }
             std::vector<std::string> entries;
             for(const auto& info : editors->get_editor_windows().list_windows())
             {
                 entries.push_back(fmt::format(R"({{"type_name":{},"title":{},"open":{},"menu_items":{}{}}})",
                                               make_json_string(info.type_name),
                                               make_json_string(info.title),
                                               bool_to_json(info.is_open),
                                               strings_to_json_array(get_window_menu_paths(ctx, info.type_name)),
                                               info.is_missing ? R"(,"missing":true)" : ""));
             }
             return {.text = fmt::format(R"({{"windows":[{}]}})", fmt::join(entries, ",")), .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "window_open",
         .description =
             "Open an editor window, or bring it to the front when it is open, as its GetWindow call does: "
             "type_name is its type's full name (window_list), title optionally sets its tab title. Its OnEnable "
             "runs when it opens. Fails when no loaded editor script defines it, or making it or its OnEnable threw "
             "(the log has the exception).",
         .input_schema_json =
             R"json({"type":"object","properties":{"type_name":{"type":"string"},"title":{"type":"string"}},"required":["type_name"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto* editors = require_editor_scripts(ctx, error);
             if(editors == nullptr || !require_open_project(ctx, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::string type_name;
             std::string title;
             read_string(args, "type_name", type_name);
             read_string(args, "title", title);
             auto& windows = editors->get_editor_windows();
             const auto type = windows.find_type(type_name);
             if(!type.valid())
             {
                 return {.text = "No loaded editor script defines a window named " + type_name +
                                 ": window_list lists the windows.",
                         .is_error = true};
             }
             const auto window = windows.open(ctx, type, title);
             if(!window.valid())
             {
                 return {.text = "The window " + type_name +
                                 " did not open: making it or its OnEnable threw (the log has the exception), or it "
                                 "closed during its OnEnable.",
                         .is_error = true};
             }
             return {.text = fmt::format(R"({{"type_name":{},"title":{},"open":true}})",
                                         make_json_string(type_name),
                                         make_json_string(windows.get_title(type_name))),
                     .is_error = false};
         },
         .mutates_scene = false});

    registry.add(
        {.name = "window_close",
         .description = "Close an editor window, as its tab's close button does: its OnDisable runs and its fields "
                        "are kept for when it opens again. A window that is not open stays closed.",
         .input_schema_json =
             R"json({"type":"object","properties":{"type_name":{"type":"string"}},"required":["type_name"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto* editors = require_editor_scripts(ctx, error);
             if(editors == nullptr)
             {
                 return {.text = error, .is_error = true};
             }
             std::string type_name;
             read_string(args, "type_name", type_name);
             auto& windows = editors->get_editor_windows();
             const auto before = find_window_info(windows, type_name);
             if(!before)
             {
                 return {.text = "No editor window is named " + type_name + ": window_list lists the windows.",
                         .is_error = true};
             }
             windows.close(ctx, type_name);
             return {.text = fmt::format(R"({{"type_name":{},"was_open":{},"open":false}})",
                                         make_json_string(type_name),
                                         bool_to_json(before->is_open)),
                     .is_error = false};
         },
         .mutates_scene = false});

    registry.add(
        {.name = "window_get_layout",
         .description =
             "Read what an editor window shows: its OnGUI runs once, drawing nothing, and its widgets are listed as "
             "inspector_get_layout lists a custom editor's (DrawFields shows as one row per field), with the window's "
             "fields and their values (window_set_fields writes them), title and open. A window that is not open is "
             "read from one made for the call from its kept fields: its OnEnable runs before and its OnDisable after. "
             "open_foldouts lists the contents of the foldouts the editor keeps, changing nothing. error is what "
             "OnGUI threw.",
         .input_schema_json =
             R"json({"type":"object","properties":{"type_name":{"type":"string"},"open_foldouts":{"type":"boolean"}},"required":["type_name"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto* editors = require_editor_scripts(ctx, error);
             if(editors == nullptr || !require_open_project(ctx, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::string type_name;
             read_string(args, "type_name", type_name);
             custom_editor_layout layout;
             read_bool(args, "open_foldouts", layout.opens_foldouts);
             auto json = window_layout_json(ctx, *editors, type_name, layout, error);
             if(json.empty())
             {
                 return {.text = error, .is_error = true};
             }
             return {.text = std::move(json), .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "window_press_button",
         .description =
             "Click a button of an editor window, as a click in the window does: its OnGUI runs with that button "
             "clicked, and in edit mode what it changes in the scene until OnGUI returns is one undo step named after "
             "the button (edit_undo takes it back). A window that is not open is clicked in one made for the call "
             "from its kept fields: its OnEnable runs before, its OnDisable after, and the fields it holds then are "
             "kept." +
             std::string(k_press_note) +
             " Returns pressed, undo_step, error when OnGUI threw, and the window as window_get_layout reads it after "
             "the click." +
             std::string(k_play_edit_note),
         .input_schema_json =
             R"json({"type":"object","properties":{"type_name":{"type":"string"},"press":{"type":"string"}},"required":["type_name","press"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto* editors = require_editor_scripts(ctx, error);
             scene* scn = nullptr;
             bool is_temporary = false;
             if(editors == nullptr || !require_open_project(ctx, error) ||
                !require_live_scene(ctx, scn, is_temporary, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::string type_name;
             std::string press;
             read_string(args, "type_name", type_name);
             read_string(args, "press", press);
             if(press.empty())
             {
                 return {.text = "Needs press, a button's press name from window_get_layout.", .is_error = true};
             }
             auto& windows = editors->get_editor_windows();
             custom_editor_layout layout;
             const bool is_recorded = press_button(press,
                                                   layout,
                                                   [&](custom_editor_layout& walk)
                                                   {
                                                       return windows.record_layout(
                                                           ctx,
                                                           editors->get_custom_editors(),
                                                           type_name,
                                                           walk,
                                                           [](const dotnet::object&)
                                                           {
                                                           },
                                                           error);
                                                   });
             if(!is_recorded)
             {
                 return {.text = error, .is_error = true};
             }
             if(!layout.pressed)
             {
                 return {.text = describe_missed_press(layout, press, "window_get_layout"), .is_error = true};
             }
             custom_editor_layout read;
             auto after = window_layout_json(ctx, *editors, type_name, read, error);
             return {.text = fmt::format(R"({{"pressed":{},"undo_step":{}{}{},"window":{}}})",
                                         make_json_string(press),
                                         bool_to_json(layout.made_undo_step),
                                         failure_to_json(layout),
                                         temporary_field(is_temporary),
                                         after.empty() ? std::string("null") : after),
                     .is_error = layout.failure.has_value()};
         },
         .mutates_scene = true});

    registry.add(
        {.name = "window_set_fields",
         .description =
             "Write fields of an editor window, as its DrawFields rows do: values maps field names to values, spelled "
             "as window_get_layout reads them. They are the window's settings, kept per project, not scene content: "
             "no undo step. A window that is not open keeps them for when it opens; its OnEnable does not run. Every "
             "value is checked first: one that cannot be written leaves every field as it was. Returns ok, applied, "
             "unknown and errors.",
         .input_schema_json =
             R"json({"type":"object","properties":{"type_name":{"type":"string"},"values":{"type":"object"}},"required":["type_name","values"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto* editors = require_editor_scripts(ctx, error);
             if(editors == nullptr || !require_open_project(ctx, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::string type_name;
             read_string(args, "type_name", type_name);
             simdjson::dom::object values;
             if(args["values"].get(values))
             {
                 return {.text = "values must be an object of field names and values.", .is_error = true};
             }
             component_apply_result result;
             const bool is_found = editors->get_editor_windows().write_fields(
                 ctx,
                 type_name,
                 [&](dotnet::object& object)
                 {
                     apply_script_object_fields(ctx, object, values, result);
                     return result.ok;
                 },
                 error);
             if(!is_found)
             {
                 return {.text = error, .is_error = true};
             }
             return {.text = component_apply_result_to_json(result), .is_error = !result.ok};
         },
         .mutates_scene = false});
}

} // namespace unravel::mcp
