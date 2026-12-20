#include "custom_editors.h"

#include <editor/editing/actions/scene_changes_action.h>
#include <editor/editing/editing_manager.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspector_script.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspectors.h>
#include <editor/hub/panels/inspector_panel/inspectors/multi_edit.h>
#include <editor/imgui/integration/imgui.h>
#include <editor/imgui/integration/imgui_style.h>
#include <engine/animation/animation.h>
#include <engine/animation/animation_controller.h>
#include <engine/assets/asset_manager.h>
#include <engine/audio/audio_clip.h>
#include <engine/video/video_clip.h>
#include <engine/ecs/prefab.h>
#include <engine/ecs/scene.h>
#include <engine/physics/destruction/destructible.h>
#include <engine/physics/physics_material.h>
#include <engine/play_mode.h>
#include <engine/rendering/font.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/scripting/ecs/systems/bindings/script_glue_common.h>
#include <engine/scripting/ecs/systems/script_interop.h>
#include <engine/scripting/ecs/systems/script_system.h>

#include <graphics/texture.h>
#include <hpp/finally.hpp>
#include <hpp/optional.hpp>
#include <imgui/imgui_internal.h>
#include <logging/logging.h>

#include <algorithm>
#include <functional>

namespace unravel
{
namespace custom_editors_detail
{

/// The custom editor, drawer or window drawing now: what the editor API's internal calls act on.
struct editor_draw
{
    rtti::context* ctx{};
    /// The script block an editor or a drawer draws; null for a window.
    const custom_editor_request* request{};
    /// The drawn script's slot, read before the code runs: a click may destroy the entity or add and remove scripts on
    /// it, which moves the script request points to.
    hpp::uuid script_slot{};
    /// The window drawn; null for an editor or a drawer.
    const editor_window_request* window{};
    /// The scene the code reaches and a click's undo step records.
    scene* target_scene{};
    custom_editor_sink* sink{};
    /// The draw this drawer's call runs inside, whose undo step it adds to; null for the outermost.
    editor_draw* parent{};
    std::string type_name;
    /// What the draw's foldouts are kept by: the script type, and a drawer's value path after it.
    std::string state_key;
    /// Whether the scripts' values may change: false while several entities are selected or the script is read only.
    bool is_editable{};
    /// The record of the editor's changes, from the first write or click until its call returns.
    std::unique_ptr<scene_changes_recording> recording;
    /// Whether the undo step merges with the one before it: writes alone merge, a click does not.
    bool merges{};
    /// Whether the scripts' values may have changed, so their OnValidate runs.
    bool needs_validation{};
    /// Whether the record became an undo step.
    bool made_undo_step{};
    inspect_result result{};
};

auto get_current_draw() -> editor_draw*&
{
    static editor_draw* current = nullptr;
    return current;
}

/// Makes @p draw the one the internal calls act on while it lives.
struct current_draw_scope
{
    explicit current_draw_scope(editor_draw& draw)
        : previous(std::exchange(get_current_draw(), &draw))
    {
    }
    ~current_draw_scope()
    {
        get_current_draw() = previous;
    }
    current_draw_scope(const current_draw_scope&) = delete;
    auto operator=(const current_draw_scope&) -> current_draw_scope& = delete;

    editor_draw* previous{};
};

/// The script block the Inspector draws now.
auto get_current_block() -> const custom_editor_request*&
{
    static const custom_editor_request* current = nullptr;
    return current;
}

/// The values whose drawers' calls run now, by block and path: a drawer's own PropertyField of its value draws the
/// default row.
auto get_drawing_paths() -> std::vector<std::pair<const custom_editor_request*, std::string>>&
{
    static std::vector<std::pair<const custom_editor_request*, std::string>> paths;
    return paths;
}

/// Makes the value at @p path of @p block one a drawer draws while it lives.
struct drawing_path_scope
{
    drawing_path_scope(const custom_editor_request& block, std::string path)
    {
        get_drawing_paths().emplace_back(&block, std::move(path));
    }
    ~drawing_path_scope()
    {
        get_drawing_paths().pop_back();
    }
    drawing_path_scope(const drawing_path_scope&) = delete;
    auto operator=(const drawing_path_scope&) -> drawing_path_scope& = delete;
};

auto is_drawing_path(const custom_editor_request& block, const std::string& path) -> bool
{
    const auto& paths = get_drawing_paths();
    return std::any_of(paths.begin(),
                       paths.end(),
                       [&](const auto& drawing)
                       {
                           return drawing.first == &block && drawing.second == path;
                       });
}

/// Editor state of foldouts and expanded properties, by script type and path: kept across reloads, never saved.
auto get_expanded_states() -> std::map<std::string, bool>&
{
    static std::map<std::string, bool> states;
    return states;
}

/// The cells each horizontal row of an editor had last frame, by script type and row: this frame lays out as many.
auto get_row_cell_counts() -> std::map<std::string, int>&
{
    static std::map<std::string, int> counts;
    return counts;
}

/// The draw the internal calls act on; raises InvalidOperationException in C# and returns null when none draws.
auto require_draw() -> editor_draw*
{
    auto* draw = get_current_draw();
    if(draw == nullptr)
    {
        dotnet::raise_exception("System",
                                "InvalidOperationException",
                                "EditorGUILayout and EditorGUI work only while an editor, a drawer or a window draws: "
                                "call them from OnInspectorGUI or OnGUI.");
    }
    return draw;
}

/**
 * @brief The draw the internal calls that read inspected scripts act on. Null, with InvalidOperationException raised in
 *        C#, when none draws or a window does: a window inspects no script. @p member names the API member.
 */
auto require_inspected_draw(const char* member) -> editor_draw*
{
    auto* draw = require_draw();
    if(draw != nullptr && draw->window != nullptr)
    {
        dotnet::raise_exception("System",
                                "InvalidOperationException",
                                fmt::format("{} reads the values of an inspected script, and a window inspects none: "
                                            "draw the window's own fields with DrawFields.",
                                            member));
        return nullptr;
    }
    return draw;
}

/// Raises @p e in C#: an internal call never lets a C++ exception unwind into managed code.
void raise_in_script(const std::exception& e)
{
    dotnet::raise_exception("System", "InvalidOperationException", e.what());
}

/**
 * @brief Restores ImGui's stacks after an editor's or a drawer's call threw partway through its widgets; the
 *        imbalance is expected, so ImGui reports nothing.
 *
 * Only the windows and tables begun since @p state go: a drawer draws inside its row's table, @p outer_table, the
 * table current when @p state was stored. ImGui's own recovery ends every table of the window, so that table is out
 * of its sight while it runs.
 */
void recover_imgui_state_quietly(const ImGuiErrorRecoveryState& state, ImGuiTable* outer_table)
{
    ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiIO& io = g.IO;
    const bool was_asserting = io.ConfigErrorRecoveryEnableAssert;
    const bool was_logging = io.ConfigErrorRecoveryEnableDebugLog;
    const bool was_showing_tooltip = io.ConfigErrorRecoveryEnableTooltip;
    io.ConfigErrorRecoveryEnableAssert = false;
    io.ConfigErrorRecoveryEnableDebugLog = false;
    io.ConfigErrorRecoveryEnableTooltip = false;
    while(g.CurrentWindowStack.Size > state.SizeOfWindowStack)
    {
        if((g.CurrentWindow->Flags & ImGuiWindowFlags_ChildWindow) == 0)
        {
            ImGui::End();
        }
        else if(g.CurrentTable != nullptr && g.CurrentTable->InnerWindow == g.CurrentWindow)
        {
            ImGui::EndTable();
        }
        else
        {
            ImGui::EndChild();
        }
    }
    if(g.CurrentWindowStack.Size == state.SizeOfWindowStack)
    {
        while(g.CurrentTable != nullptr && g.CurrentTable != outer_table &&
              g.CurrentTable->InnerWindow == g.CurrentWindow)
        {
            ImGui::EndTable();
        }
        ImGuiTable* const table = g.CurrentTable;
        g.CurrentTable = nullptr;
        ImGui::ErrorRecoveryTryToRecoverWindowState(&state);
        g.CurrentTable = table;
    }
    io.ConfigErrorRecoveryEnableAssert = was_asserting;
    io.ConfigErrorRecoveryEnableDebugLog = was_logging;
    io.ConfigErrorRecoveryEnableTooltip = was_showing_tooltip;
}

auto get_first_line(const std::string& text) -> std::string
{
    return text.substr(0, text.find('\n'));
}

/// What a script threw as a note names it: "InvalidOperationException: <message>".
auto describe_thrown(const dotnet::thunk_exception& e) -> std::string
{
    const auto& full_name = e.exception_typename();
    const auto dot = full_name.rfind('.');
    const auto name = dot == std::string::npos ? full_name : full_name.substr(dot + 1);
    const auto message = get_first_line(e.message());
    return message.empty() ? name : name + ": " + message;
}

/// @p text with a period at its end, unless it ends a sentence already.
auto end_sentence(std::string text) -> std::string
{
    if(text.empty() || (text.back() != '.' && text.back() != '!' && text.back() != '?'))
    {
        text += '.';
    }
    return text;
}

auto is_playing(rtti::context& ctx) -> bool
{
    return ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
}

/// The block's identity across frames: the entity and the script's slot.
auto make_editor_key(const custom_editor_request& request) -> int64_t
{
    size_t key = std::hash<const void*>{}(request.owner.registry());
    const auto combine = [&key](size_t value)
    {
        key ^= value + 0x9e3779b97f4a7c15ULL + (key << 6) + (key >> 2);
    };
    combine(std::hash<uint32_t>{}(entt::to_integral(request.owner.entity())));
    combine(std::hash<hpp::uuid>{}(request.script->slot));
    return static_cast<int64_t>(key);
}

/// The identity across frames of the drawer of the value at @p path of the block @p request.
auto make_drawer_key(const custom_editor_request& request, const std::string& path) -> int64_t
{
    auto key = static_cast<size_t>(make_editor_key(request));
    key ^= std::hash<std::string>{}(path) + 0x9e3779b97f4a7c15ULL + (key << 6) + (key >> 2);
    return static_cast<int64_t>(key);
}

/// Starts recording the editor's changes as the undo step @p name, when none records yet; a step a click starts does
/// not merge. While playing nothing is recorded: the changes go to the running game.
void begin_editor_change(editor_draw& draw, const std::string& name, bool merges)
{
    draw.needs_validation = true;
    if(draw.parent != nullptr)
    {
        begin_editor_change(*draw.parent, name, merges);
        return;
    }
    if(draw.recording)
    {
        draw.merges = draw.merges && merges;
        return;
    }
    if(is_playing(*draw.ctx))
    {
        return;
    }
    if(draw.target_scene == nullptr)
    {
        return;
    }
    // A window's record starts with no entities saved: it saves what the code reaches.
    static const std::vector<entt::handle> no_targets;
    const auto& targets = draw.request != nullptr ? draw.request->targets : no_targets;
    auto recording = std::make_unique<scene_changes_recording>(*draw.target_scene, name, targets);
    if(!recording->is_recording())
    {
        APPLOG_WARNING("'{}' changed the scene while another change was recorded, so it made no undo step.", name);
        return;
    }
    draw.recording = std::move(recording);
    draw.merges = merges;
}

/// Runs OnValidate of the scripts the editor may have changed: the drawn one, and the first of its type on each other
/// entity edited.
void validate_edited_scripts(editor_draw& draw)
{
    auto& scripts = draw.ctx->get_cached<script_system>();
    const auto& request = *draw.request;
    if(const auto* comp = request.owner.valid() ? request.owner.try_get<script_component>() : nullptr;
       comp != nullptr)
    {
        const auto drawn = comp->get_script_component_by_slot(draw.script_slot);
        if(drawn.pinned)
        {
            scripts.validate_script(request.owner, drawn);
        }
    }
    for(const auto& target : request.targets)
    {
        if(target == request.owner || !target.valid())
        {
            continue;
        }
        const auto* comp = target.try_get<script_component>();
        if(comp == nullptr)
        {
            continue;
        }
        for(const auto& script : comp->get_script_components())
        {
            if(script.pinned && script.pinned->get_object().get_type().get_fullname() == draw.type_name)
            {
                scripts.validate_script(target, script);
                break;
            }
        }
    }
}

/// After the editor's call: OnValidate, then the record becomes the undo step. A drawer's call inside another call
/// leaves both to that call; a window inspects no script to validate.
void finish_editor_change(editor_draw& draw)
{
    if(draw.needs_validation)
    {
        if(draw.parent == nullptr && draw.request != nullptr)
        {
            validate_edited_scripts(draw);
        }
        draw.result.changed = true;
        draw.result.edit_finished = true;
        draw.result.change_recorded = true;
    }
    if(!draw.recording)
    {
        return;
    }
    const std::string name = draw.recording->get_name();
    auto record = draw.recording->finish();
    draw.recording.reset();
    if(!record.action)
    {
        return;
    }
    record.action->merges_with_same_name = draw.merges;
    auto& em = draw.ctx->get_cached<editing_manager>();
    const editing_manager::undo_scope scope(&em);
    em.do_action(name, record.action);
    draw.made_undo_step = true;
}

/// The Inspector's sink: each widget is a row of the Inspector, drawn with its own widgets where it has one.
class imgui_sink final : public custom_editor_sink
{
public:
    /**
     * @param host The host whose drawers draw the values the editor or drawer asks a drawer for.
     * @param state_key What the rows' cell counts are kept by.
     * @param member_row What the rows labelled as a drawer's member show from the member's row; null for an editor.
     * @param window The window drawn, whose fields window_fields draws; null for an editor or a drawer.
     */
    imgui_sink(rtti::context& ctx,
               custom_editor_host& host,
               const custom_editor_request& request,
               std::string type_name,
               std::string state_key,
               bool commands_disabled,
               const custom_drawer_row* member_row = nullptr,
               const editor_window_request* window = nullptr)
        : ctx_(ctx)
        , host_(host)
        , request_(request)
        , type_name_(std::move(type_name))
        , state_key_(std::move(state_key))
        , commands_disabled_(commands_disabled)
        , member_row_(member_row)
        , window_(window)
    {
    }

    auto get_result() const -> const inspect_result&
    {
        return result_;
    }

    auto property_field(const std::vector<std::string>& path, const std::string& label) -> bool override
    {
        next_cell();
        std::string id;
        for(const auto& segment : path)
        {
            id += "/" + segment;
        }
        const widget_id widget(*this, id);
        const script_member_filter_scope filter(path, label, {});
        return draw_rows();
    }

    auto drawer_field(const std::string& path, const std::string& label) -> int override
    {
        next_cell();
        const widget_id widget(*this, "/" + path);
        custom_drawer_row row;
        row.label = label;
        const auto drawn = host_.draw_property(ctx_, path, row);
        if(!drawn)
        {
            return -1;
        }
        result_ |= *drawn;
        return drawn->changed ? 1 : 0;
    }

    auto default_inspector(const std::vector<std::string>& excluded) -> bool override
    {
        next_cell();
        const widget_id widget(*this, "##default_rows");
        const script_member_filter_scope filter({}, {}, excluded);
        return draw_rows();
    }

    auto window_fields(const std::vector<std::string>& excluded) -> bool override
    {
        next_cell();
        const widget_id widget(*this, "##window_fields");
        if(window_ == nullptr || !window_->object)
        {
            return false;
        }
        const script_member_filter_scope filter({}, {}, excluded);
        const script_member_owner_scope owner(window_->object);
        entt::meta_any object{std::in_place_type<dotnet::object_pinned_ptr>, window_->object};
        meta_any_proxy proxy;
        proxy.impl->name = type_name_;
        proxy.impl->type_name = type_name_;
        proxy.impl->getter = [pinned = window_->object](entt::meta_any& result)
        {
            result = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned};
            return true;
        };
        // Each row writes its member into the window itself: there is nothing above the window to write.
        proxy.impl->setter = [](meta_any_proxy&, const entt::meta_any&, uint64_t)
        {
            return true;
        };
        var_info info;
        info.is_copyable = false;
        // Entity fields pick and show the entities of the scene the window's code reaches.
        auto& inspected = ctx_.get_cached<inspector_context>();
        entt::registry* const previous_registry = inspected.inspected_registry;
        inspected.inspected_registry = window_->target_scene != nullptr ? window_->target_scene->registry.get() : nullptr;
        const auto restore_registry = hpp::finally(
            [&]()
            {
                inspected.inspected_registry = previous_registry;
            });
        // The fields are the window's settings, not part of the scene: an edit makes no undo step.
        const inspect_without_undo_scope no_undo;
        const inspect_result drawn = inspect_var(ctx_, object, proxy, info);
        result_ |= drawn;
        return drawn.changed;
    }

    auto value_field(const std::string& label, entt::meta_any& value, const entt::attributes& attributes) -> bool override
    {
        const bool is_label_shown = next_cell(label);
        const widget_id widget(*this, label);
        const row_layout row(*this, is_label_shown ? std::string() : label);
        auto proxy = make_proxy(value, label);
        var_info info;
        info.is_property = true;
        // The value is the caller's copy: the script's values change only through SerializedProperty.
        const inspect_without_undo_scope no_undo;
        return inspect_var(ctx_, value, proxy, info, entt::make_custom<entt::attributes>(attributes)).changed;
    }

    auto popup(const std::string& label, int index, const std::vector<std::string>& options) -> int override
    {
        const bool is_label_shown = next_cell(label);
        const widget_id widget(*this, label);
        const row_layout row(*this, is_label_shown ? std::string() : label);
        int chosen = index;
        const bool is_shown = index >= 0 && index < static_cast<int>(options.size());
        ImGui::BeginDisabled(ImGui::IsReadonly());
        if(ImGui::BeginCombo("##popup", is_shown ? options[index].c_str() : ""))
        {
            for(int i = 0; i < static_cast<int>(options.size()); ++i)
            {
                ImGui::PushID(i);
                if(ImGui::Selectable(options[i].c_str(), i == index))
                {
                    chosen = i;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        return chosen;
    }

    auto flags(const std::string& label,
               int64_t value,
               const std::vector<std::string>& names,
               const std::vector<int64_t>& values) -> int64_t override
    {
        const bool is_label_shown = next_cell(label);
        const widget_id widget(*this, label);
        const row_layout row(*this, is_label_shown ? std::string() : label);
        const auto count = std::min(names.size(), values.size());
        std::string preview;
        for(size_t i = 0; i < count; ++i)
        {
            if(values[i] != 0 && (value & values[i]) == values[i])
            {
                preview += (preview.empty() ? "" : ", ") + names[i];
            }
        }
        if(preview.empty())
        {
            preview = "Nothing";
        }
        int64_t chosen = value;
        ImGui::BeginDisabled(ImGui::IsReadonly());
        if(ImGui::BeginCombo("##flags", preview.c_str()))
        {
            for(size_t i = 0; i < count; ++i)
            {
                const bool is_set = values[i] == 0 ? chosen == 0 : (chosen & values[i]) == values[i];
                ImGui::PushID(static_cast<int>(i));
                if(ImGui::Selectable(names[i].c_str(), is_set, ImGuiSelectableFlags_NoAutoClosePopups))
                {
                    chosen = values[i] == 0 ? 0 : (is_set ? chosen & ~values[i] : chosen | values[i]);
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        return chosen;
    }

    auto min_max_slider(const std::string& label, math::vec2 value, float min, float max) -> math::vec2 override
    {
        const bool is_label_shown = next_cell(label);
        const widget_id widget(*this, label);
        const row_layout row(*this, is_label_shown ? std::string() : label);
        const float speed = max > min ? (max - min) / 200.0f : 0.01f;
        ImGui::DragFloatRange2("##range", &value.x, &value.y, speed, min, max);
        return value;
    }

    void label_field(const std::string& label, const std::string& text) override
    {
        const bool is_label_shown = next_cell(text.empty() ? std::string() : label);
        const widget_id widget(*this, label);
        if(text.empty())
        {
            ImGui::TextWrapped("%s", label.c_str());
            return;
        }
        const row_layout row(*this, is_label_shown ? std::string() : label);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(text.c_str());
    }

    void help_box(const std::string& message, int type) override
    {
        next_cell();
        const widget_id widget(*this, "##help_box");
        const char* icon = nullptr;
        ImU32 color = imgui_style::get_muted_text_color_u32();
        switch(type)
        {
            case 1:
                icon = ICON_MDI_INFORMATION_OUTLINE;
                color = ImGui::ColorConvertFloat4ToU32(imgui_style::get_accent_color());
                break;
            case 2:
                icon = ICON_MDI_ALERT;
                color = imgui_style::get_warning_color_u32();
                break;
            case 3:
                icon = ICON_MDI_ALERT_CIRCLE;
                color = imgui_style::get_error_color_u32();
                break;
            default:
                break;
        }
        draw_inspector_help_box("##box", icon, color, message);
    }

    auto foldout(const std::string& label, bool is_open, bool /*is_kept_by_editor*/) -> bool override
    {
        next_cell();
        const widget_id widget(*this, label);
        ImGui::SetNextItemOpen(is_open);
        return ImGui::TreeNodeEx("##foldout",
                                 ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth,
                                 "%s",
                                 label.c_str());
    }

    void space(float pixels) override
    {
        next_cell();
        // In pixels at a display scale of 100%, where the Inspector's text has the size its font was loaded at.
        const float scale = ImGui::GetFontSize() / ImGui::GetFont()->LegacySize;
        ImGui::Dummy(ImVec2(0.0f, std::max(0.0f, pixels) * scale));
    }

    void separator() override
    {
        next_cell();
        ImGui::Separator();
    }

    void begin_scope(scope_kind kind, bool flag) override
    {
        open_scope scope{kind};
        switch(kind)
        {
            case scope_kind::horizontal:
                next_cell();
                scope.key = state_key_ + "#" + std::to_string(row_count_++);
                ImGui::PushID(scope.key.c_str());
                // The row's cells open at its first widget, whose label may go in the label column first.
                scope.is_table_pending = true;
                break;
            case scope_kind::vertical:
                next_cell();
                ImGui::BeginGroup();
                break;
            case scope_kind::disabled:
                scope.flag = flag;
                ImGui::BeginDisabled(flag);
                ImGui::PushReadonly(flag || ImGui::IsReadonly());
                break;
            case scope_kind::indent:
                ImGui::Indent();
                break;
        }
        scopes_.push_back(std::move(scope));
    }

    auto end_scope(scope_kind kind) -> bool override
    {
        if(scopes_.empty() || scopes_.back().kind != kind)
        {
            return false;
        }
        auto scope = std::move(scopes_.back());
        scopes_.pop_back();
        switch(kind)
        {
            case scope_kind::horizontal:
                if(scope.is_table_open)
                {
                    ImGui::EndTable();
                }
                scope.label_row.reset();
                ImGui::PopID();
                get_row_cell_counts()[scope.key] = std::max(1, scope.cells);
                break;
            case scope_kind::vertical:
                ImGui::EndGroup();
                break;
            case scope_kind::disabled:
                ImGui::PopReadonly();
                ImGui::EndDisabled();
                break;
            case scope_kind::indent:
                ImGui::Unindent();
                break;
        }
        return true;
    }

    void close_scopes() override
    {
        while(!scopes_.empty())
        {
            end_scope(scopes_.back().kind);
        }
    }

    auto button(const std::string& text) -> bool override
    {
        next_cell();
        const widget_id widget(*this, text);
        ImGui::BeginDisabled(ImGui::IsReadonly());
        const bool is_clicked = ImGui::Button((text + "##button").c_str(), ImVec2(-FLT_MIN, 0.0f));
        ImGui::EndDisabled();
        return is_clicked;
    }

    void command_button(const script_commands::command* command,
                        const std::string& method,
                        const std::string& text) override
    {
        next_cell();
        const widget_id widget(*this, "##command/" + method);
        if(command == nullptr)
        {
            draw_inspector_help_box("##box",
                                    ICON_MDI_ALERT,
                                    imgui_style::get_warning_color_u32(),
                                    fmt::format("{} has no [ContextMenu] method named '{}', so CommandButton has "
                                                "nothing to run.",
                                                type_name_,
                                                method));
            return;
        }
        const auto refusal = script_commands::get_refusal(ctx_);
        ImGui::BeginDisabled(commands_disabled_ || !refusal.empty());
        const std::string shown = text.empty() ? command->label : text;
        if(ImGui::Button((shown + "##command").c_str(), ImVec2(-FLT_MIN, 0.0f)))
        {
            script_commands::queue_run(ctx_, command->id, request_.targets);
        }
        ImGui::SetItemTooltipEx("%s", script_commands::get_tooltip(*command, refusal).c_str());
        ImGui::EndDisabled();
    }

    void progress_bar(float value, const std::string& text) override
    {
        next_cell();
        const widget_id widget(*this, "##progress");
        ImGui::ProgressBar(std::clamp(value, 0.0f, 1.0f), ImVec2(-FLT_MIN, 0.0f), text.empty() ? nullptr : text.c_str());
    }

    void set_mixed(bool is_mixed) override
    {
        is_mixed_ = is_mixed;
    }

private:
    /// The id of one widget: its label, and how many widgets with that label came before it in this call.
    struct widget_id
    {
        widget_id(imgui_sink& sink, const std::string& label)
        {
            ImGui::PushID(label.c_str());
            ImGui::PushID(sink.label_counts_[label]++);
        }
        ~widget_id()
        {
            ImGui::PopID();
            ImGui::PopID();
        }
        widget_id(const widget_id&) = delete;
        auto operator=(const widget_id&) -> widget_id& = delete;
    };

    /// A row with @p label on the left, or the whole width for a widget without a label.
    struct row_layout
    {
        row_layout(imgui_sink& sink, const std::string& label)
        {
            if(label.empty())
            {
                ImGui::PushItemWidth(-FLT_MIN);
                is_full_width = true;
                return;
            }
            layout.emplace();
            const auto* member = sink.member_row_;
            if(member != nullptr && label == member->label)
            {
                layout->set_data(label, member->tooltip);
                layout->set_notes_row(member->notes_object, member->notes_property);
                if(member->menu_items)
                {
                    layout->set_menu_items(member->menu_items);
                }
            }
            else
            {
                layout->set_data(label);
            }
            layout->set_mixed(sink.is_mixed_);
            layout->push_layout();
        }
        ~row_layout()
        {
            if(is_full_width)
            {
                ImGui::PopItemWidth();
            }
        }
        row_layout(const row_layout&) = delete;
        auto operator=(const row_layout&) -> row_layout& = delete;

        hpp::optional<property_layout> layout;
        bool is_full_width{};
    };

    struct open_scope
    {
        scope_kind kind{};
        bool flag{};
        /// A horizontal row whose cells open at its first widget.
        bool is_table_pending{};
        bool is_table_open{};
        int cells{};
        std::string key;
        /// The label of a horizontal row's first widget, in the label column with the row's cells beside it.
        std::unique_ptr<row_layout> label_row;
    };

    /**
     * @brief Moves to the next cell when the widget is in a horizontal row. The innermost row or column decides: the
     *        disabled and indent scopes inside it lay nothing out. The first widget of a row, labelled @p label, puts
     *        its label in the label column, with the row's cells beside it, as a row of its own would.
     * @return Whether the row shows @p label: the widget then draws without it.
     */
    auto next_cell(const std::string& label = {}) -> bool
    {
        for(auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope)
        {
            if(scope->kind == scope_kind::vertical)
            {
                return false;
            }
            if(scope->kind != scope_kind::horizontal)
            {
                continue;
            }
            ++scope->cells;
            bool is_label_shown = false;
            if(scope->is_table_pending)
            {
                scope->is_table_pending = false;
                if(!label.empty())
                {
                    scope->label_row = std::make_unique<row_layout>(*this, label);
                    is_label_shown = true;
                }
                const int cells = std::max(1, get_row_cell_counts()[scope->key]);
                scope->is_table_open = ImGui::BeginTable("##row", cells, ImGuiTableFlags_SizingStretchSame);
            }
            if(scope->is_table_open)
            {
                ImGui::TableNextColumn();
            }
            return is_label_shown;
        }
        return false;
    }

    /// The script's default rows, limited by the filter in scope.
    auto draw_rows() -> bool
    {
        // A drawer's rows are named from the script, not from the value the drawer draws.
        const prefab_override_path_cut_scope script_path(ctx_.get_cached<prefab_override_context>(),
                                                         request_.path_depth);
        const inspect_result drawn =
            inspect_var(ctx_, *request_.object, request_.object_proxy, request_.object_info);
        result_ |= drawn;
        return drawn.changed;
    }

    rtti::context& ctx_;
    custom_editor_host& host_;
    const custom_editor_request& request_;
    std::string type_name_;
    std::string state_key_;
    bool commands_disabled_{};
    const custom_drawer_row* member_row_{};
    const editor_window_request* window_{};
    bool is_mixed_{};
    int row_count_{};
    std::map<std::string, int> label_counts_;
    std::vector<open_scope> scopes_;
    inspect_result result_{};
};

/**
 * @brief The sink of a layout read for agents: each widget is listed in a custom_editor_layout, nothing is drawn, and
 *        every widget returns the value it was given, so the code changes nothing but through the one click a press
 *        asks for.
 */
class layout_sink final : public custom_editor_sink
{
public:
    layout_sink(rtti::context& ctx, custom_editor_layout& layout)
        : ctx_(ctx)
        , layout_(layout)
    {
    }

    auto property_field(const std::vector<std::string>& path, const std::string& label) -> bool override
    {
        auto& rows = add(custom_editor_widget::kind::rows, label);
        rows.path = fmt::format("{}", fmt::join(path, "."));
        return false;
    }

    auto drawer_field(const std::string& path, const std::string& label) -> int override
    {
        // The element's row, as the rows of members are listed: its drawer's widgets are not.
        add(custom_editor_widget::kind::rows, label).path = path;
        return 0;
    }

    auto default_inspector(const std::vector<std::string>& excluded) -> bool override
    {
        add(custom_editor_widget::kind::rows, {}).excluded = excluded;
        return false;
    }

    auto window_fields(const std::vector<std::string>& excluded) -> bool override
    {
        add(custom_editor_widget::kind::rows, {}).excluded = excluded;
        return false;
    }

    auto value_field(const std::string& label, entt::meta_any& value, const entt::attributes& attributes) -> bool override
    {
        auto& field = add(custom_editor_widget::kind::value, label);
        // A copy: the value lives in the caller's frame.
        field.value = value;
        field.min = read_bound(attributes, "min");
        field.max = read_bound(attributes, "max");
        return false;
    }

    auto popup(const std::string& label, int index, const std::vector<std::string>& options) -> int override
    {
        auto& field = add(custom_editor_widget::kind::popup, label);
        field.value = index;
        field.options = options;
        return index;
    }

    auto flags(const std::string& label,
               int64_t value,
               const std::vector<std::string>& names,
               const std::vector<int64_t>& values) -> int64_t override
    {
        auto& field = add(custom_editor_widget::kind::flags, label);
        field.value = value;
        field.options = names;
        field.option_values = values;
        return value;
    }

    auto min_max_slider(const std::string& label, math::vec2 value, float min, float max) -> math::vec2 override
    {
        auto& field = add(custom_editor_widget::kind::range, label);
        field.value = value;
        field.min = min;
        field.max = max;
        return value;
    }

    void label_field(const std::string& label, const std::string& text) override
    {
        add(custom_editor_widget::kind::label, label).value = text;
    }

    void help_box(const std::string& message, int type) override
    {
        add(custom_editor_widget::kind::help_box, message).message_type = type;
    }

    auto foldout(const std::string& label, bool is_open, bool is_kept_by_editor) -> bool override
    {
        auto& field = add(custom_editor_widget::kind::foldout, label);
        field.is_open = is_open;
        return is_open || (is_kept_by_editor && layout_.opens_foldouts);
    }

    void space(float /*pixels*/) override
    {
    }

    void separator() override
    {
    }

    void begin_scope(scope_kind kind, bool flag) override
    {
        scopes_.emplace_back(kind, kind == scope_kind::disabled && flag);
    }

    auto end_scope(scope_kind kind) -> bool override
    {
        if(scopes_.empty() || scopes_.back().first != kind)
        {
            return false;
        }
        scopes_.pop_back();
        return true;
    }

    void close_scopes() override
    {
        scopes_.clear();
    }

    auto button(const std::string& text) -> bool override
    {
        auto& field = add(custom_editor_widget::kind::button, text);
        field.press_name = make_press_name(text);
        return take_press(field);
    }

    void command_button(const script_commands::command* command,
                        const std::string& method,
                        const std::string& text) override
    {
        const std::string shown = !text.empty() || command == nullptr ? text : command->label;
        auto& field = add(custom_editor_widget::kind::command_button, shown.empty() ? method : shown);
        field.path = method;
        field.press_name = make_press_name(field.label);
        if(command == nullptr)
        {
            field.is_disabled = true;
            return;
        }
        field.command = command->id;
        field.is_disabled = field.is_disabled || !script_commands::get_refusal(ctx_).empty();
        take_press(field);
    }

    void progress_bar(float value, const std::string& text) override
    {
        add(custom_editor_widget::kind::progress_bar, text).value = value;
    }

    void set_mixed(bool /*is_mixed*/) override
    {
    }

    auto is_drawn() const -> bool override
    {
        return false;
    }

private:
    auto add(custom_editor_widget::kind type, const std::string& label) -> custom_editor_widget&
    {
        auto& widget = layout_.widgets.emplace_back();
        widget.type = type;
        widget.label = label;
        widget.is_disabled = is_disabled();
        return widget;
    }

    /// Whether a disabled scope that disables is open.
    auto is_disabled() const -> bool
    {
        return std::any_of(scopes_.begin(),
                           scopes_.end(),
                           [](const auto& scope)
                           {
                               return scope.second;
                           });
    }

    /// @p label, then "#2", "#3" for the next buttons labelled the same.
    auto make_press_name(const std::string& label) -> std::string
    {
        const int seen = press_counts_[label]++;
        return seen == 0 ? label : fmt::format("{}#{}", label, seen + 1);
    }

    /// Whether @p field is the button the press names and can be clicked: the draw then clicks it, once. A read names
    /// no button, so even a button without a label is not clicked.
    auto take_press(const custom_editor_widget& field) -> bool
    {
        if(layout_.press.empty() || layout_.pressed || field.is_disabled || field.press_name != layout_.press)
        {
            return false;
        }
        layout_.pressed = layout_.widgets.size() - 1;
        return true;
    }

    static auto read_bound(const entt::attributes& attributes, const char* key) -> hpp::optional<double>
    {
        const auto found = attributes.find(key);
        if(found == attributes.end())
        {
            return {};
        }
        entt::meta_any bound = found->second;
        if(bound.allow_cast<double>())
        {
            return bound.cast<double>();
        }
        return {};
    }

    rtti::context& ctx_;
    custom_editor_layout& layout_;
    /// The scopes open, and whether each disables.
    std::vector<std::pair<scope_kind, bool>> scopes_;
    std::map<std::string, int> press_counts_;
};

template<typename T>
auto draw_asset_field(custom_editor_sink& sink, asset_manager& assets, const std::string& label, const hpp::uuid& uid)
    -> hpp::uuid
{
    asset_handle<T> asset = uid.is_nil() ? asset_handle<T>{} : assets.get_asset<T>(uid);
    entt::meta_any value = entt::forward_as_meta(asset);
    if(!sink.value_field(label, value, {}))
    {
        return uid;
    }
    return asset ? asset.uid() : hpp::uuid{};
}

using asset_field_drawer = hpp::uuid (*)(custom_editor_sink&, asset_manager&, const std::string&, const hpp::uuid&);

/// The drawer of the asset field of a C# asset type, by its name; null for a name that is no asset type.
auto find_asset_field_drawer(const std::string& type_name) -> asset_field_drawer
{
    // clang-format off
    static const std::map<std::string, asset_field_drawer> drawers = {
        {"Texture",             &draw_asset_field<gfx::texture>},
        {"Material",            &draw_asset_field<material>},
        {"Mesh",                &draw_asset_field<mesh>},
        {"AnimationClip",       &draw_asset_field<animation_clip>},
        {"AnimationController", &draw_asset_field<animation_controller>},
        {"Prefab",              &draw_asset_field<prefab>},
        {"Scene",               &draw_asset_field<scene_prefab>},
        {"PhysicsMaterial",     &draw_asset_field<physics_material>},
        {"Destructible",        &draw_asset_field<destructible>},
        {"AudioClip",           &draw_asset_field<audio_clip>},
        {"VideoClip",           &draw_asset_field<video_clip>},
        {"Font",                &draw_asset_field<font>},
    };
    // clang-format on
    const auto found = drawers.find(type_name);
    return found == drawers.end() ? nullptr : found->second;
}

/// Draws a value of type @p T through the sink and returns it as the user left it.
template<typename T>
auto draw_value(const std::string& label, T value, const entt::attributes& attributes = {}) -> T
{
    auto* draw = require_draw();
    if(draw == nullptr)
    {
        return value;
    }
    try
    {
        entt::meta_any var = entt::forward_as_meta(value);
        draw->sink->value_field(label, var, attributes);
    }
    catch(const std::exception& e)
    {
        raise_in_script(e);
    }
    return value;
}

// The internal calls of Unravel.EditorTools.EditorInternal.

auto internal_m2n_get_target_count() -> int
{
    auto* draw = require_inspected_draw("An editor");
    return draw == nullptr ? 0 : static_cast<int>(draw->request->targets.size());
}

auto internal_m2n_get_target(int index) -> entt::entity
{
    auto* draw = require_inspected_draw("An editor");
    if(draw == nullptr || index < 0 || index >= static_cast<int>(draw->request->targets.size()))
    {
        return entt::entity(0);
    }
    const auto& target = draw->request->targets[index];
    return target.valid() ? target.entity() : entt::entity(0);
}

auto internal_m2n_is_editable() -> bool
{
    auto* draw = require_inspected_draw("SerializedProperty");
    return draw != nullptr && draw->is_editable;
}

auto internal_m2n_is_override(const std::vector<std::string>& segments) -> bool
{
    auto* draw = require_inspected_draw("SerializedProperty.isPrefabOverride");
    if(draw == nullptr)
    {
        return false;
    }
    auto& override_ctx = draw->ctx->get_cached<prefab_override_context>();
    if(!override_ctx.is_active)
    {
        return false;
    }
    // The value's path is named from the script, whatever row a drawer draws now. The value is overridden when its own
    // path or a path above it is.
    const prefab_override_path_cut_scope script_path(override_ctx, draw->request->path_depth);
    bool is_overridden = false;
    size_t pushed = 0;
    for(const auto& segment : segments)
    {
        override_ctx.push_segment(segment, segment);
        ++pushed;
        if(override_ctx.is_path_overridden())
        {
            is_overridden = true;
            break;
        }
    }
    for(; pushed > 0; --pushed)
    {
        override_ctx.pop_segment();
    }
    return is_overridden;
}

auto internal_m2n_get_expanded(const std::string& path) -> bool
{
    auto* draw = require_inspected_draw("SerializedProperty.isExpanded");
    if(draw == nullptr)
    {
        return false;
    }
    const auto& states = get_expanded_states();
    const auto found = states.find(draw->type_name + "/" + path);
    return found != states.end() && found->second;
}

void internal_m2n_set_expanded(const std::string& path, bool expanded)
{
    if(auto* draw = require_inspected_draw("SerializedProperty.isExpanded"); draw != nullptr)
    {
        get_expanded_states()[draw->type_name + "/" + path] = expanded;
    }
}

void internal_m2n_begin_change(const std::string& name)
{
    if(auto* draw = require_inspected_draw("SerializedProperty"); draw != nullptr)
    {
        begin_editor_change(*draw, name, true);
    }
}

void internal_m2n_set_mixed(bool mixed)
{
    if(auto* draw = require_draw(); draw != nullptr)
    {
        draw->sink->set_mixed(mixed);
    }
}

auto internal_m2n_property_field(const std::vector<std::string>& path, const std::string& label) -> bool
{
    auto* draw = require_inspected_draw("PropertyField");
    if(draw == nullptr)
    {
        return false;
    }
    try
    {
        return draw->sink->property_field(path, label);
    }
    catch(const std::exception& e)
    {
        raise_in_script(e);
        return false;
    }
}

auto internal_m2n_drawer_field(const std::string& path, const std::string& label) -> int
{
    auto* draw = require_inspected_draw("PropertyField");
    if(draw == nullptr)
    {
        return -1;
    }
    try
    {
        return draw->sink->drawer_field(path, label);
    }
    catch(const std::exception& e)
    {
        raise_in_script(e);
        return -1;
    }
}

auto internal_m2n_default_inspector(const std::vector<std::string>& excluded) -> bool
{
    auto* draw = require_inspected_draw("DrawDefaultInspector");
    if(draw == nullptr)
    {
        return false;
    }
    try
    {
        return draw->sink->default_inspector(excluded);
    }
    catch(const std::exception& e)
    {
        raise_in_script(e);
        return false;
    }
}

auto internal_m2n_draw_fields(const std::vector<std::string>& excluded) -> bool
{
    auto* draw = require_draw();
    if(draw == nullptr)
    {
        return false;
    }
    if(draw->window == nullptr)
    {
        dotnet::raise_exception("System",
                                "InvalidOperationException",
                                "DrawFields draws an editor window's fields: call it from the window's OnGUI.");
        return false;
    }
    try
    {
        return draw->sink->window_fields(excluded);
    }
    catch(const std::exception& e)
    {
        raise_in_script(e);
        return false;
    }
}

auto internal_m2n_int_field(const std::string& label, int value, int min, int max, bool is_slider) -> int
{
    entt::attributes attributes;
    if(is_slider)
    {
        attributes["min"] = min;
        attributes["max"] = max;
    }
    return draw_value<int>(label, value, attributes);
}

auto internal_m2n_long_field(const std::string& label, int64_t value) -> int64_t
{
    return draw_value<int64_t>(label, value);
}

auto internal_m2n_float_field(const std::string& label, float value, float min, float max, bool is_slider) -> float
{
    entt::attributes attributes;
    if(is_slider)
    {
        attributes["min"] = min;
        attributes["max"] = max;
    }
    return draw_value<float>(label, value, attributes);
}

auto internal_m2n_double_field(const std::string& label, double value) -> double
{
    return draw_value<double>(label, value);
}

auto internal_m2n_text_field(const std::string& label, const std::string& value, bool is_area) -> std::string
{
    entt::attributes attributes;
    if(is_area)
    {
        attributes["multiline"] = true;
        attributes["wrap"] = true;
        attributes["min_lines"] = 3;
        attributes["max_lines"] = 12;
    }
    return draw_value<std::string>(label, value, attributes);
}

auto internal_m2n_toggle(const std::string& label, bool value) -> bool
{
    return draw_value<bool>(label, value);
}

auto internal_m2n_vector2_field(const std::string& label, math::vec2 value) -> math::vec2
{
    return draw_value<math::vec2>(label, value);
}

auto internal_m2n_vector3_field(const std::string& label, math::vec3 value) -> math::vec3
{
    return draw_value<math::vec3>(label, value);
}

auto internal_m2n_vector4_field(const std::string& label, math::vec4 value) -> math::vec4
{
    return draw_value<math::vec4>(label, value);
}

auto internal_m2n_color_field(const std::string& label, math::color value, bool show_alpha, bool hdr) -> math::color
{
    entt::attributes attributes;
    if(!show_alpha)
    {
        attributes["opaque"] = true;
    }
    if(hdr)
    {
        attributes["hdr"] = true;
    }
    return draw_value<math::color>(label, value, attributes);
}

auto internal_m2n_min_max_slider(const std::string& label, math::vec2 value, float min, float max) -> math::vec2
{
    auto* draw = require_draw();
    return draw == nullptr ? value : draw->sink->min_max_slider(label, value, min, max);
}

auto internal_m2n_popup(const std::string& label, int index, const std::vector<std::string>& options) -> int
{
    auto* draw = require_draw();
    return draw == nullptr ? index : draw->sink->popup(label, index, options);
}

auto internal_m2n_flags(const std::string& label,
                        int64_t value,
                        const std::vector<std::string>& names,
                        const std::vector<int64_t>& values) -> int64_t
{
    auto* draw = require_draw();
    return draw == nullptr ? value : draw->sink->flags(label, value, names, values);
}

auto internal_m2n_asset_field(const std::string& label, const std::string& type_name, const hpp::uuid& value)
    -> hpp::uuid
{
    auto* draw = require_draw();
    if(draw == nullptr)
    {
        return value;
    }
    const auto drawer = find_asset_field_drawer(type_name);
    if(drawer == nullptr)
    {
        dotnet::raise_exception("System",
                                "InvalidOperationException",
                                fmt::format("ObjectField draws assets the Inspector can pick; {} is not one.", type_name));
        return value;
    }
    try
    {
        return drawer(*draw->sink, draw->ctx->get_cached<asset_manager>(), label, value);
    }
    catch(const std::exception& e)
    {
        raise_in_script(e);
        return value;
    }
}

auto internal_m2n_entity_field(const std::string& label, entt::entity value) -> entt::entity
{
    auto* draw = require_draw();
    if(draw == nullptr)
    {
        return value;
    }
    auto* registry = draw->request != nullptr       ? draw->request->owner.registry()
                     : draw->target_scene != nullptr ? draw->target_scene->registry.get()
                                                     : nullptr;
    entt::handle entity;
    if(registry != nullptr && value != entt::entity(0) && registry->valid(value))
    {
        entity = entt::handle(*registry, value);
    }
    try
    {
        entt::meta_any var = entt::forward_as_meta(entity);
        if(!draw->sink->value_field(label, var, {}))
        {
            return value;
        }
    }
    catch(const std::exception& e)
    {
        raise_in_script(e);
        return value;
    }
    return entity ? entity.entity() : entt::entity(0);
}

void internal_m2n_label_field(const std::string& label, const std::string& text)
{
    if(auto* draw = require_draw(); draw != nullptr)
    {
        draw->sink->label_field(label, text);
    }
}

void internal_m2n_help_box(const std::string& message, int type)
{
    if(auto* draw = require_draw(); draw != nullptr)
    {
        draw->sink->help_box(message, type);
    }
}

auto internal_m2n_foldout(const std::string& label, int open) -> bool
{
    auto* draw = require_draw();
    if(draw == nullptr)
    {
        return false;
    }
    // Without a state from the script, the editor keeps it.
    auto& states = get_expanded_states();
    const std::string key = draw->state_key + "/foldout/" + label;
    const bool is_kept = open < 0;
    bool is_open = open != 0;
    if(is_kept)
    {
        const auto found = states.find(key);
        is_open = found != states.end() && found->second;
    }
    const bool now = draw->sink->foldout(label, is_open, is_kept);
    if(is_kept && draw->sink->is_drawn())
    {
        states[key] = now;
    }
    return now;
}

void internal_m2n_space(float pixels)
{
    if(auto* draw = require_draw(); draw != nullptr)
    {
        draw->sink->space(pixels);
    }
}

void internal_m2n_separator()
{
    if(auto* draw = require_draw(); draw != nullptr)
    {
        draw->sink->separator();
    }
}

auto to_scope_kind(int kind) -> hpp::optional<custom_editor_sink::scope_kind>
{
    if(kind < 0 || kind > static_cast<int>(custom_editor_sink::scope_kind::indent))
    {
        return {};
    }
    return static_cast<custom_editor_sink::scope_kind>(kind);
}

void internal_m2n_begin_scope(int kind, bool flag)
{
    auto* draw = require_draw();
    const auto scope = to_scope_kind(kind);
    if(draw != nullptr && scope)
    {
        draw->sink->begin_scope(*scope, flag);
    }
}

void internal_m2n_end_scope(int kind)
{
    auto* draw = require_draw();
    const auto scope = to_scope_kind(kind);
    if(draw != nullptr && scope && !draw->sink->end_scope(*scope))
    {
        dotnet::raise_exception("System",
                                "InvalidOperationException",
                                "A scope ended that is not the innermost one open: end scopes in the reverse of the "
                                "order they began, or open them with using.");
    }
}

auto internal_m2n_button(const std::string& text) -> bool
{
    auto* draw = require_draw();
    if(draw == nullptr)
    {
        return false;
    }
    const bool is_clicked = draw->sink->button(text);
    if(is_clicked)
    {
        // What the code changes until the editor's call returns is the click's undo step.
        begin_editor_change(*draw, text, false);
    }
    return is_clicked;
}

void internal_m2n_command_button(const std::string& method, const std::string& text)
{
    auto* draw = require_inspected_draw("CommandButton");
    if(draw == nullptr)
    {
        return;
    }
    const auto type = draw->request->script->pinned->get_object().get_type();
    const script_commands::command* found = nullptr;
    for(const auto* command : script_commands::find_context_menus(*draw->ctx, type))
    {
        if(command->method == method)
        {
            found = command;
            break;
        }
    }
    draw->sink->command_button(found, method, text);
}

void internal_m2n_progress_bar(float value, const std::string& text)
{
    if(auto* draw = require_draw(); draw != nullptr)
    {
        draw->sink->progress_bar(value, text);
    }
}

} // namespace custom_editors_detail

using namespace custom_editors_detail;

struct custom_editor_host::invokers
{
    dotnet::type editor_type;
    dotnet::type drawer_type;
    dotnet::method_invoker<std::string(dotnet::type)> register_editor;
    dotnet::method_invoker<std::string(dotnet::type)> register_drawer;
    dotnet::method_invoker<int32_t()> get_drawer_count;
    dotnet::method_invoker<void()> clear;
    dotnet::method_invoker<int32_t(dotnet::type)> has_editor;
    dotnet::method_invoker<int32_t(dotnet::type, std::string)> find_member_drawer;
    dotnet::method_invoker<void(dotnet::object, int64_t)> draw;
    dotnet::method_invoker<void(dotnet::object, int64_t, std::string, std::string)> draw_property;
    dotnet::method_invoker<int32_t()> sweep;
    dotnet::method_invoker<std::string(dotnet::type)> get_editor_name;
    dotnet::method_invoker<std::vector<std::string>(dotnet::type)> get_member_drawers;
};

custom_editor_block_scope::custom_editor_block_scope(const custom_editor_request& request)
    : previous_(std::exchange(get_current_block(), &request))
{
}

custom_editor_block_scope::~custom_editor_block_scope()
{
    get_current_block() = previous_;
}

auto custom_editor_block_scope::get_current() -> const custom_editor_request*
{
    return get_current_block();
}

custom_editor_host::custom_editor_host() = default;
custom_editor_host::~custom_editor_host() = default;

void custom_editor_host::register_internal_calls()
{
    auto reg = dotnet::internal_call_registry("Unravel.EditorTools.EditorInternal");
    reg.add_internal_call("internal_m2n_get_target_count", script_internal_call(internal_m2n_get_target_count));
    reg.add_internal_call("internal_m2n_get_target", script_internal_call(internal_m2n_get_target));
    reg.add_internal_call("internal_m2n_is_editable", script_internal_call(internal_m2n_is_editable));
    reg.add_internal_call("internal_m2n_is_override", script_internal_call(internal_m2n_is_override));
    reg.add_internal_call("internal_m2n_get_expanded", script_internal_call(internal_m2n_get_expanded));
    reg.add_internal_call("internal_m2n_set_expanded", script_internal_call(internal_m2n_set_expanded));
    reg.add_internal_call("internal_m2n_begin_change", script_internal_call(internal_m2n_begin_change));
    reg.add_internal_call("internal_m2n_set_mixed", script_internal_call(internal_m2n_set_mixed));
    reg.add_internal_call("internal_m2n_property_field", script_internal_call(internal_m2n_property_field));
    reg.add_internal_call("internal_m2n_drawer_field", script_internal_call(internal_m2n_drawer_field));
    reg.add_internal_call("internal_m2n_default_inspector", script_internal_call(internal_m2n_default_inspector));
    reg.add_internal_call("internal_m2n_draw_fields", script_internal_call(internal_m2n_draw_fields));
    reg.add_internal_call("internal_m2n_int_field", script_internal_call(internal_m2n_int_field));
    reg.add_internal_call("internal_m2n_long_field", script_internal_call(internal_m2n_long_field));
    reg.add_internal_call("internal_m2n_float_field", script_internal_call(internal_m2n_float_field));
    reg.add_internal_call("internal_m2n_double_field", script_internal_call(internal_m2n_double_field));
    reg.add_internal_call("internal_m2n_text_field", script_internal_call(internal_m2n_text_field));
    reg.add_internal_call("internal_m2n_toggle", script_internal_call(internal_m2n_toggle));
    reg.add_internal_call("internal_m2n_vector2_field", script_internal_call(internal_m2n_vector2_field));
    reg.add_internal_call("internal_m2n_vector3_field", script_internal_call(internal_m2n_vector3_field));
    reg.add_internal_call("internal_m2n_vector4_field", script_internal_call(internal_m2n_vector4_field));
    reg.add_internal_call("internal_m2n_color_field", script_internal_call(internal_m2n_color_field));
    reg.add_internal_call("internal_m2n_min_max_slider", script_internal_call(internal_m2n_min_max_slider));
    reg.add_internal_call("internal_m2n_popup", script_internal_call(internal_m2n_popup));
    reg.add_internal_call("internal_m2n_flags", script_internal_call(internal_m2n_flags));
    reg.add_internal_call("internal_m2n_asset_field", script_internal_call(internal_m2n_asset_field));
    reg.add_internal_call("internal_m2n_entity_field", script_internal_call(internal_m2n_entity_field));
    reg.add_internal_call("internal_m2n_label_field", script_internal_call(internal_m2n_label_field));
    reg.add_internal_call("internal_m2n_help_box", script_internal_call(internal_m2n_help_box));
    reg.add_internal_call("internal_m2n_foldout", script_internal_call(internal_m2n_foldout));
    reg.add_internal_call("internal_m2n_space", script_internal_call(internal_m2n_space));
    reg.add_internal_call("internal_m2n_separator", script_internal_call(internal_m2n_separator));
    reg.add_internal_call("internal_m2n_begin_scope", script_internal_call(internal_m2n_begin_scope));
    reg.add_internal_call("internal_m2n_end_scope", script_internal_call(internal_m2n_end_scope));
    reg.add_internal_call("internal_m2n_button", script_internal_call(internal_m2n_button));
    reg.add_internal_call("internal_m2n_command_button", script_internal_call(internal_m2n_command_button));
    reg.add_internal_call("internal_m2n_progress_bar", script_internal_call(internal_m2n_progress_bar));
}

void custom_editor_host::on_api_loaded(const dotnet::assembly& api)
{
    invokers_.reset();
    try
    {
        auto host = api.get_type("Unravel.EditorTools", "EditorHost");
        auto editor = api.get_type("Unravel.EditorTools", "Editor");
        auto drawer = api.get_type("Unravel.EditorTools", "PropertyDrawer");
        if(!host.valid() || !editor.valid() || !drawer.valid())
        {
            APPLOG_ERROR("The editor's script library has no EditorHost, Editor or PropertyDrawer type, so custom "
                         "editors and drawers do not draw.");
            return;
        }
        auto loaded = std::make_unique<invokers>();
        loaded->editor_type = editor;
        loaded->drawer_type = drawer;
        loaded->register_editor =
            dotnet::make_method_invoker<std::string(dotnet::type)>(host.get_method("internal_n2m_register", 1));
        loaded->register_drawer =
            dotnet::make_method_invoker<std::string(dotnet::type)>(host.get_method("internal_n2m_register_drawer", 1));
        loaded->get_drawer_count =
            dotnet::make_method_invoker<int32_t()>(host.get_method("internal_n2m_get_drawer_count", 0));
        loaded->clear = dotnet::make_method_invoker<void()>(host.get_method("internal_n2m_clear", 0));
        loaded->has_editor =
            dotnet::make_method_invoker<int32_t(dotnet::type)>(host.get_method("internal_n2m_has_editor", 1));
        loaded->find_member_drawer = dotnet::make_method_invoker<int32_t(dotnet::type, std::string)>(
            host.get_method("internal_n2m_find_member_drawer", 2));
        loaded->draw =
            dotnet::make_method_invoker<void(dotnet::object, int64_t)>(host.get_method("internal_n2m_draw", 2));
        loaded->draw_property = dotnet::make_method_invoker<void(dotnet::object, int64_t, std::string, std::string)>(
            host.get_method("internal_n2m_draw_property", 4));
        loaded->sweep = dotnet::make_method_invoker<int32_t()>(host.get_method("internal_n2m_sweep", 0));
        loaded->get_editor_name =
            dotnet::make_method_invoker<std::string(dotnet::type)>(host.get_method("internal_n2m_get_editor_name", 1));
        loaded->get_member_drawers = dotnet::make_method_invoker<std::vector<std::string>(dotnet::type)>(
            host.get_method("internal_n2m_get_member_drawers", 1));
        invokers_ = std::move(loaded);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
    }
    needs_registration_ = true;
    has_editor_.clear();
    member_drawers_.clear();
}

void custom_editor_host::on_api_unloading()
{
    clear();
    invokers_.reset();
    libraries_.clear();
}

void custom_editor_host::set_libraries(std::vector<dotnet::assembly> libraries)
{
    clear();
    libraries_ = std::move(libraries);
    needs_registration_ = true;
}

void custom_editor_host::clear()
{
    if(invokers_ && (has_live_editors_ || !has_editor_.empty() || !libraries_.empty()))
    {
        try
        {
            invokers_->clear();
        }
        catch(const dotnet::exception& e)
        {
            script_system::log_exception(e);
        }
    }
    has_live_editors_ = false;
    has_drawers_ = false;
    has_editor_.clear();
    member_drawers_.clear();
    failures_.clear();
    drawer_failures_.clear();
    logged_failures_.clear();
    needs_registration_ = true;
}

void custom_editor_host::register_editors()
{
    needs_registration_ = false;
    if(!invokers_)
    {
        return;
    }
    const auto warn_once = [this](const std::string& problem)
    {
        if(!problem.empty() && logged_failures_.insert(std::hash<std::string>{}(problem)).second)
        {
            APPLOG_WARNING("{}", problem);
        }
    };
    for(const auto& library : libraries_)
    {
        if(!library.valid())
        {
            continue;
        }
        try
        {
            for(const auto& type : library.get_types_derived_from(invokers_->editor_type))
            {
                warn_once(invokers_->register_editor(type));
            }
            for(const auto& type : library.get_types_derived_from(invokers_->drawer_type))
            {
                warn_once(invokers_->register_drawer(type));
            }
        }
        catch(const dotnet::exception& e)
        {
            script_system::log_exception(e);
        }
    }
    try
    {
        has_drawers_ = invokers_->get_drawer_count() > 0;
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
    }
}

auto custom_editor_host::has_editor(const dotnet::type& type) -> bool
{
    if(!invokers_ || !type.valid())
    {
        return false;
    }
    if(needs_registration_)
    {
        register_editors();
    }
    const auto name = type.get_fullname();
    const auto found = has_editor_.find(name);
    if(found != has_editor_.end())
    {
        return found->second;
    }
    bool has = false;
    try
    {
        has = invokers_->has_editor(type) != 0;
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
    }
    has_editor_[name] = has;
    return has;
}

auto custom_editor_host::draw(rtti::context& ctx, const custom_editor_request& request) -> inspect_result
{
    const auto object = request.script->pinned->get_object();
    const auto type_name = object.get_type().get_fullname();
    if(failures_.contains(type_name))
    {
        return draw_failed(ctx, request, type_name);
    }
    auto* scn = script_system::find_owner_scene(request.owner);
    if(!invokers_ || scn == nullptr)
    {
        ImGui::PushReadonly(ImGui::IsReadonly() || multi_edit::is_active());
        const inspect_result result = inspect_var(ctx, *request.object, request.object_proxy, request.object_info);
        ImGui::PopReadonly();
        return result;
    }

    imgui_sink sink(ctx, *this, request, type_name, type_name, ImGui::IsReadonly());
    editor_draw draw;
    draw.ctx = &ctx;
    draw.request = &request;
    draw.script_slot = request.script->slot;
    draw.target_scene = scn;
    draw.sink = &sink;
    draw.type_name = type_name;
    draw.state_key = type_name;
    draw.is_editable = !ImGui::IsReadonly() && !multi_edit::is_active();

    // Several entities' script values are shown, not edited, as the default rows show them.
    ImGui::PushReadonly(ImGui::IsReadonly() || multi_edit::is_active());
    ImGuiErrorRecoveryState imgui_state;
    ImGui::ErrorRecoveryStoreState(&imgui_state);
    ImGuiTable* const outer_table = ImGui::GetCurrentContext()->CurrentTable;
    hpp::optional<editor_failure> failure;
    {
        const current_draw_scope current(draw);
        failure = run_noting_failure(ctx,
                                     scn,
                                     type_name,
                                     [&]()
                                     {
                                         invokers_->draw(object, make_editor_key(request));
                                     });
        sink.close_scopes();
    }
    if(failure)
    {
        recover_imgui_state_quietly(imgui_state, outer_table);
    }
    ImGui::PopReadonly();
    has_live_editors_ = true;

    finish_editor_change(draw);
    draw.result |= sink.get_result();
    if(failure)
    {
        failures_[type_name] = std::move(*failure);
    }
    return draw.result;
}

auto custom_editor_host::draw_failed(rtti::context& ctx, const custom_editor_request& request, const std::string& type_name)
    -> inspect_result
{
    const auto& failure = failures_[type_name];
    draw_inspector_help_box("##custom_editor_failed",
                            ICON_MDI_ALERT_CIRCLE,
                            imgui_style::get_error_color_u32(),
                            fmt::format("{} The default rows show until a value changes or the scripts reload.",
                                        end_sentence(fmt::format("The custom editor of {} threw {}",
                                                                 type_name,
                                                                 failure.summary))));
    ImGui::SetItemTooltipEx("%s", failure.details.c_str());
    ImGui::PushReadonly(ImGui::IsReadonly() || multi_edit::is_active());
    const inspect_result result = inspect_var(ctx, *request.object, request.object_proxy, request.object_info);
    ImGui::PopReadonly();
    if(result.changed)
    {
        failures_.erase(type_name);
    }
    return result;
}

void custom_editor_host::draw_drawer_failure(const std::string& path, const editor_failure& failure)
{
    draw_inspector_help_box("##drawer_failed",
                            ICON_MDI_ALERT_CIRCLE,
                            imgui_style::get_error_color_u32(),
                            fmt::format("{} The default row shows until the scripts reload.",
                                        end_sentence(fmt::format("The drawer of {} threw {}", path, failure.summary))));
    ImGui::SetItemTooltipEx("%s", failure.details.c_str());
}

auto custom_editor_host::note_failure(const std::string& key, const dotnet::exception& e, std::string summary)
    -> editor_failure
{
    editor_failure failure{std::move(summary), e.what()};
    if(logged_failures_.insert(std::hash<std::string>{}(key + failure.details)).second)
    {
        script_system::log_exception(e);
    }
    return failure;
}

auto custom_editor_host::find_member_drawer(const dotnet::type& owner, const std::string& member) -> member_drawer
{
    if(!invokers_ || !owner.valid())
    {
        return member_drawer::none;
    }
    if(needs_registration_)
    {
        register_editors();
    }
    if(!has_drawers_)
    {
        return member_drawer::none;
    }
    const auto key = owner.get_fullname() + "/" + member;
    const auto found = member_drawers_.find(key);
    if(found != member_drawers_.end())
    {
        return found->second;
    }
    auto kind = member_drawer::none;
    try
    {
        switch(invokers_->find_member_drawer(owner, member))
        {
            case 1:
                kind = member_drawer::row;
                break;
            case 2:
                kind = member_drawer::elements;
                break;
            default:
                break;
        }
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
    }
    member_drawers_[key] = kind;
    return kind;
}

auto custom_editor_host::draw_property(rtti::context& ctx, const std::string& path, const custom_drawer_row& row)
    -> hpp::optional<inspect_result>
{
    const auto* block = custom_editor_block_scope::get_current();
    if(!invokers_ || block == nullptr || block->script == nullptr || !block->script->pinned ||
       is_drawing_path(*block, path))
    {
        return {};
    }
    auto* scn = script_system::find_owner_scene(block->owner);
    if(scn == nullptr)
    {
        return {};
    }
    const auto object = block->script->pinned->get_object();
    const auto type_name = object.get_type().get_fullname();
    const auto failure_key = type_name + "/" + path;
    if(const auto failed = drawer_failures_.find(failure_key); failed != drawer_failures_.end())
    {
        draw_drawer_failure(path, failed->second);
        return {};
    }

    const std::string state_key = type_name + "/" + path;
    imgui_sink sink(ctx, *this, *block, type_name, state_key, ImGui::IsReadonly(), &row);
    editor_draw draw;
    draw.ctx = &ctx;
    draw.request = block;
    draw.script_slot = block->script->slot;
    draw.target_scene = scn;
    draw.sink = &sink;
    draw.parent = get_current_draw();
    draw.type_name = type_name;
    draw.state_key = state_key;
    draw.is_editable = !ImGui::IsReadonly() && !multi_edit::is_active();

    ImGuiErrorRecoveryState imgui_state;
    ImGui::ErrorRecoveryStoreState(&imgui_state);
    ImGuiTable* const outer_table = ImGui::GetCurrentContext()->CurrentTable;
    hpp::optional<editor_failure> failure;
    {
        const current_draw_scope current(draw);
        const drawing_path_scope drawing(*block, path);
        // A drawer that throws for each value it draws is logged once: each value's row shows its note.
        failure = run_noting_failure(ctx,
                                     scn,
                                     type_name,
                                     [&]()
                                     {
                                         invokers_->draw_property(object, make_drawer_key(*block, path), path, row.label);
                                     });
        sink.close_scopes();
    }
    if(failure)
    {
        recover_imgui_state_quietly(imgui_state, outer_table);
    }
    has_live_editors_ = true;

    finish_editor_change(draw);
    draw.result |= sink.get_result();
    if(failure)
    {
        draw_drawer_failure(path, *failure);
        drawer_failures_[failure_key] = std::move(*failure);
        return {};
    }
    return draw.result;
}

auto custom_editor_host::draw_window(rtti::context& ctx,
                                     const editor_window_request& window,
                                     const std::function<void()>& on_gui) -> hpp::optional<custom_editor_failure>
{
    // The calls that would read the block's script refuse a window before they reach the sink.
    static const custom_editor_request no_block;
    imgui_sink sink(ctx, *this, no_block, window.type_name, window.type_name, false, nullptr, &window);
    editor_draw draw;
    draw.ctx = &ctx;
    draw.window = &window;
    draw.target_scene = window.target_scene;
    draw.sink = &sink;
    draw.type_name = window.type_name;
    draw.state_key = window.type_name;
    draw.is_editable = true;

    ImGuiErrorRecoveryState imgui_state;
    ImGui::ErrorRecoveryStoreState(&imgui_state);
    ImGuiTable* const outer_table = ImGui::GetCurrentContext()->CurrentTable;
    hpp::optional<editor_failure> failure;
    {
        const current_draw_scope current(draw);
        failure = run_noting_failure(ctx, window.target_scene, window.type_name, on_gui);
        sink.close_scopes();
    }
    if(failure)
    {
        recover_imgui_state_quietly(imgui_state, outer_table);
    }
    finish_editor_change(draw);
    return failure;
}

auto custom_editor_host::run_noting_failure(rtti::context& ctx,
                                            scene* scn,
                                            const std::string& failure_key,
                                            const std::function<void()>& call) -> hpp::optional<custom_editor_failure>
{
    try
    {
        if(scn != nullptr)
        {
            ctx.get_cached<script_system>().run_in_script_scene(*scn, call);
        }
        else
        {
            call();
        }
    }
    catch(const dotnet::thunk_exception& e)
    {
        return note_failure(failure_key, e, describe_thrown(e));
    }
    catch(const dotnet::exception& e)
    {
        return note_failure(failure_key, e, get_first_line(e.what()));
    }
    return {};
}

void custom_editor_host::record_layout(rtti::context& ctx,
                                       const custom_editor_request& request,
                                       custom_editor_layout& layout)
{
    const auto object = request.script->pinned->get_object();
    const auto type = object.get_type();
    auto* scn = script_system::find_owner_scene(request.owner);
    if(!invokers_ || scn == nullptr || !has_editor(type))
    {
        // The default block: the rows, then the commands the Inspector shows as buttons under them.
        layout.widgets.emplace_back().type = custom_editor_widget::kind::rows;
        layout_sink sink(ctx, layout);
        for(const auto* command : script_commands::find_context_menus(ctx, type))
        {
            if(command->show_as_button)
            {
                sink.command_button(command, command->method, {});
            }
        }
        return;
    }
    const auto type_name = type.get_fullname();
    layout_sink sink(ctx, layout);
    editor_draw draw;
    draw.ctx = &ctx;
    draw.request = &request;
    draw.script_slot = request.script->slot;
    draw.target_scene = scn;
    draw.sink = &sink;
    draw.type_name = type_name;
    draw.state_key = type_name;
    // A read drops the writes the editor makes: only a press changes the script.
    draw.is_editable = !layout.press.empty();
    {
        const current_draw_scope current(draw);
        // An editor of its own, so the Inspector's keeps its state and targets.
        const auto key = static_cast<int64_t>(static_cast<size_t>(make_editor_key(request)) ^ 0x6c61796f7574ULL);
        layout.failure = run_noting_failure(ctx,
                                            scn,
                                            type_name,
                                            [&]()
                                            {
                                                invokers_->draw(object, key);
                                            });
        sink.close_scopes();
    }
    has_live_editors_ = true;
    finish_editor_change(draw);
    layout.made_undo_step = draw.made_undo_step;
}

void custom_editor_host::record_window_layout(rtti::context& ctx,
                                              const editor_window_request& window,
                                              const std::function<void()>& on_gui,
                                              custom_editor_layout& layout)
{
    layout_sink sink(ctx, layout);
    editor_draw draw;
    draw.ctx = &ctx;
    draw.window = &window;
    draw.target_scene = window.target_scene;
    draw.sink = &sink;
    draw.type_name = window.type_name;
    draw.state_key = window.type_name;
    draw.is_editable = true;
    {
        const current_draw_scope current(draw);
        layout.failure = run_noting_failure(ctx, window.target_scene, window.type_name, on_gui);
        sink.close_scopes();
    }
    finish_editor_change(draw);
    layout.made_undo_step = draw.made_undo_step;
}

auto custom_editor_host::get_editor_name(const dotnet::type& type) -> std::string
{
    if(!has_editor(type))
    {
        return {};
    }
    try
    {
        return invokers_->get_editor_name(type);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
    }
    return {};
}

auto custom_editor_host::get_member_drawer_names(const dotnet::type& type)
    -> std::vector<std::pair<std::string, std::string>>
{
    std::vector<std::pair<std::string, std::string>> drawers;
    if(!invokers_ || !type.valid())
    {
        return drawers;
    }
    if(needs_registration_)
    {
        register_editors();
    }
    if(!has_drawers_)
    {
        return drawers;
    }
    try
    {
        // Member and drawer names, in pairs.
        const auto names = invokers_->get_member_drawers(type);
        for(size_t i = 0; i + 1 < names.size(); i += 2)
        {
            drawers.emplace_back(names[i], names[i + 1]);
        }
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
    }
    return drawers;
}

void custom_editor_host::end_frame()
{
    if(!invokers_ || !has_live_editors_)
    {
        return;
    }
    try
    {
        has_live_editors_ = invokers_->sweep() > 0;
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
    }
}

} // namespace unravel
