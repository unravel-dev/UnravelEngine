#pragma once

#include <editor/editing/script_commands.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspector.h>
#include <engine/scripting/ecs/components/script_component.h>

#include <context/context.hpp>
#include <dotnetpp/dotnetpp.h>
#include <entt/entity/handle.hpp>
#include <math/math.h>

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace unravel
{

/**
 * @brief Where the widget calls of a C# custom editor go (EditorGUILayout): the Inspector's sink draws them with
 *        ImGui. Each call is one widget, in the order the editor makes them.
 */
class custom_editor_sink
{
public:
    /// The scopes EditorGUILayout and EditorGUI open, numbered as EditorInternal numbers them.
    enum class scope_kind
    {
        horizontal = 0,
        vertical = 1,
        disabled = 2,
        indent = 3,
    };

    virtual ~custom_editor_sink() = default;

    /// The default row of the member at @p path (member names from the script down), labelled @p label when not
    /// empty. Returns whether it changed the value.
    virtual auto property_field(const std::vector<std::string>& path, const std::string& label) -> bool = 0;
    /// The default rows of every member but @p excluded. Returns whether one changed a value.
    virtual auto default_inspector(const std::vector<std::string>& excluded) -> bool = 0;
    /**
     * @brief A row that edits @p value in place with the Inspector's widget for its type. @p attributes are what the
     *        Inspector's widgets read from meta attributes: a number's "min" and "max", "opaque" and "hdr" for a color,
     *        "multiline" for text. Returns whether the value changed.
     */
    virtual auto value_field(const std::string& label, entt::meta_any& value, const entt::attributes& attributes)
        -> bool = 0;
    /// A dropdown of @p options; returns the index chosen, @p index when none was.
    virtual auto popup(const std::string& label, int index, const std::vector<std::string>& options) -> int = 0;
    /// A dropdown of flags, each checked on or off; returns the flags as left.
    virtual auto flags(const std::string& label,
                       int64_t value,
                       const std::vector<std::string>& names,
                       const std::vector<int64_t>& values) -> int64_t = 0;
    /// A range of two handles between @p min and @p max; returns the range as left.
    virtual auto min_max_slider(const std::string& label, math::vec2 value, float min, float max) -> math::vec2 = 0;
    /// A line of text, or a read-only row of @p label and @p text.
    virtual void label_field(const std::string& label, const std::string& text) = 0;
    /// A box of text; @p type is a MessageType (0 none, 1 info, 2 warning, 3 error).
    virtual void help_box(const std::string& message, int type) = 0;
    /// A foldout drawn open or closed as @p is_open says; returns its state as left.
    virtual auto foldout(const std::string& label, bool is_open) -> bool = 0;
    /// A gap of @p pixels at a display scale of 100%.
    virtual void space(float pixels) = 0;
    virtual void separator() = 0;
    /// Opens a scope; @p flag is whether a disabled scope disables.
    virtual void begin_scope(scope_kind kind, bool flag) = 0;
    /// Closes the innermost scope when it is of @p kind; returns false when it is not.
    virtual auto end_scope(scope_kind kind) -> bool = 0;
    /// Closes the scopes a call left open, after it returned or threw.
    virtual void close_scopes() = 0;
    /// A button; returns whether it was clicked.
    virtual auto button(const std::string& text) -> bool = 0;
    /// A button that runs @p command on the scripts the editor draws; a note when @p command is null, naming
    /// @p method, which is no [ContextMenu] command of the script.
    virtual void command_button(const script_commands::command* command,
                                const std::string& method,
                                const std::string& text) = 0;
    /// A progress bar at @p value, 0 to 1.
    virtual void progress_bar(float value, const std::string& text) = 0;
    /// Draws the next rows' labels as showing values that differ, until set back.
    virtual void set_mixed(bool is_mixed) = 0;
};

/// The script block a custom editor draws in the Inspector.
struct custom_editor_request
{
    /// The entity the Inspector shows.
    entt::handle owner;
    /// The script drawn, of @p owner.
    const script_component::script_object* script{};
    /// Every entity the Inspector edits, @p owner among them.
    std::vector<entt::handle> targets;
    /// The script's object as the Inspector draws it, and its proxy, whose writes record undo steps and run
    /// OnValidate: the default rows draw through them.
    entt::meta_any* object{};
    meta_any_proxy object_proxy;
    var_info object_info;
};

/**
 * @brief Draws the scripts whose type has a C# custom editor ([CustomEditor] on an Editor of the editor's libraries)
 *        with that editor, through the editor API's EditorHost.
 *
 * Writes through SerializedProperty and clicks of EditorGUILayout.Button are recorded, from the first until the
 * editor's call returns, as one undo step that records prefab overrides; the frames of one drag merge. OnValidate runs
 * on the scripts after. While playing they change the running game. An editor that throws gives way to the default rows
 * under a note naming the exception until a value changes or the libraries reload, and its exception is logged once.
 */
class custom_editor_host
{
public:
    custom_editor_host();
    ~custom_editor_host();
    custom_editor_host(const custom_editor_host&) = delete;
    auto operator=(const custom_editor_host&) -> custom_editor_host& = delete;

    /// Registers the editor API's internal calls; before its library loads.
    static void register_internal_calls();

    /// The editor API's library loaded: binds the calls into its EditorHost.
    void on_api_loaded(const dotnet::assembly& api);
    /// The editor API's library is about to unload.
    void on_api_unloading();
    /**
     * @brief The editor libraries loaded now, the editor's API first: their editors register at the next look-up.
     *        Drops every editor first (OnDisable).
     */
    void set_libraries(std::vector<dotnet::assembly> libraries);
    /// Drops every editor (OnDisable) and every registration: before any script library unloads, since editors keep
    /// the scripts they draw.
    void clear();

    /// Whether a custom editor draws the scripts of @p type. Main thread.
    auto has_editor(const dotnet::type& type) -> bool;
    /// Draws @p request's script with its custom editor, or its default rows when the editor threw. Main thread.
    auto draw(rtti::context& ctx, const custom_editor_request& request) -> inspect_result;
    /// Drops the editors no Inspector drew this frame; once a frame.
    void end_frame();

private:
    struct invokers;

    /// What a script type's editor threw: the exception's type and message for the note, its whole text for the
    /// note's tooltip.
    struct editor_failure
    {
        std::string summary;
        std::string details;
    };

    void register_editors();
    /// The default rows under a note naming what the script type's editor threw.
    auto draw_failed(rtti::context& ctx, const custom_editor_request& request, const std::string& type_name)
        -> inspect_result;

    std::unique_ptr<invokers> invokers_;
    std::vector<dotnet::assembly> libraries_;
    bool needs_registration_{};
    /// Whether an editor may be alive in EditorHost, so end_frame has editors to look at.
    bool has_live_editors_{};
    /// Script type full name -> whether an editor draws it.
    std::map<std::string, bool> has_editor_;
    /// Script type full name -> what its editor threw last.
    std::map<std::string, editor_failure> failures_;
    /// The exception texts logged, once each.
    std::set<size_t> logged_failures_;
};

} // namespace unravel
