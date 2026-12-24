#pragma once

#include <editor/editing/script_commands.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspector.h>
#include <engine/scripting/ecs/components/script_component.h>

#include <context/context.hpp>
#include <dotnetpp/dotnetpp.h>
#include <entt/entity/handle.hpp>
#include <hpp/optional.hpp>
#include <math/math.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace unravel
{

struct scene;

/**
 * @brief Where the widget calls of a C# custom editor go (EditorGUILayout): the Inspector's sink draws them with
 *        ImGui, a layout sink lists them for agents. Each call is one widget, in the order the editor makes them.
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
    /// The value at @p path ("waves[2]", as SerializedProperty names it) drawn by its C# drawer, labelled @p label.
    /// Returns 1 when it changed the value, 0 when not, and -1 when no drawer drew it: the caller draws its widget.
    virtual auto drawer_field(const std::string& path, const std::string& label) -> int = 0;
    /// The default rows of every member but @p excluded. Returns whether one changed a value.
    virtual auto default_inspector(const std::vector<std::string>& excluded) -> bool = 0;
    /// The rows of the public fields and properties of the editor window drawn, but @p excluded; their edits make no
    /// undo step. Returns whether one changed a value.
    virtual auto window_fields(const std::vector<std::string>& excluded) -> bool = 0;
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
    /// A foldout drawn open or closed as @p is_open says; returns its state as left. @p is_kept_by_editor: the editor
    /// keeps its state (Foldout(label)), not the code (Foldout(bool, label)).
    virtual auto foldout(const std::string& label, bool is_open, bool is_kept_by_editor) -> bool = 0;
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
    /// Whether the widgets are drawn for a person, who changes what the editor keeps of them (a foldout's state); a
    /// layout read for an agent changes none of it.
    virtual auto is_drawn() const -> bool
    {
        return true;
    }
};

/// What an editor's, a drawer's or a window's C# code threw, for the note that says so.
struct custom_editor_failure
{
    /// The exception's type and the first line of its message.
    std::string summary;
    /// The exception's whole text, its stack included.
    std::string details;
};

/// One widget a custom editor's or an editor window's code made, as a layout lists it for agents.
struct custom_editor_widget
{
    enum class kind
    {
        /// Default rows: PropertyField of a member, DrawDefaultInspector, or a window's DrawFields.
        rows,
        /// A field of a value the code passes: IntField, FloatField, TextField, Toggle, the vector and color fields,
        /// ObjectField, EntityField.
        value,
        popup,
        flags,
        range,
        label,
        help_box,
        foldout,
        button,
        command_button,
        progress_bar,
    };

    kind type{};
    /// The widget's label; a label field's label, a help box's or a progress bar's text.
    std::string label;
    /// Rows: the member's names from the script down, joined by '.', or empty for every member but @p excluded. A
    /// command button: its [ContextMenu] method.
    std::string path;
    /// Rows: the members left out.
    std::vector<std::string> excluded;
    /// What the widget shows: a value field's value, a popup's index (int), the flags (int64_t), a range (math::vec2),
    /// a progress bar's value (float), a label field's text (std::string).
    entt::meta_any value;
    /// A popup's options, or the flags' names with @p option_values their values.
    std::vector<std::string> options;
    std::vector<int64_t> option_values;
    /// A slider's or a range's bounds.
    hpp::optional<double> min;
    hpp::optional<double> max;
    /// A help box's MessageType: 0 none, 1 info, 2 warning, 3 error.
    int message_type{};
    /// Whether a foldout is open.
    bool is_open{};
    /// Whether it takes no edit or click now: it sits in a disabled scope, or a command cannot run now.
    bool is_disabled{};
    /// A button's or a command button's name for a press: its label, then "#2", "#3" for the next ones with it.
    std::string press_name;
    /// A command button's command, as scripts_run_command names it; empty when the script has no such command.
    std::string command;
};

/// What a layout draw of a custom editor or an editor window records, and the button it clicks.
struct custom_editor_layout
{
    /// The press name (custom_editor_widget::press_name) of the button the draw clicks; empty for a read.
    std::string press;
    /// Whether foldouts the editor keeps (Foldout(label)) draw open, so their contents are listed; their kept state
    /// does not change. A foldout whose state the code keeps draws as the code says.
    bool opens_foldouts{};

    /// The widgets, in the order the code made them, up to where it returned or threw.
    std::vector<custom_editor_widget> widgets;
    /// The index in @p widgets of the button @p press clicked; nothing when none did. A command button is not run by
    /// the draw: the caller runs its command.
    hpp::optional<size_t> pressed;
    /// Whether the click made an undo step.
    bool made_undo_step{};
    /// What the code threw, logged once per text.
    hpp::optional<custom_editor_failure> failure;
};

/// The script block a custom editor draws in the Inspector.
struct custom_editor_request
{
    /// The entity the Inspector shows.
    entt::handle owner;
    /// The script drawn, of @p owner.
    const script_component::script_object* script{};
    /// Every entity the Inspector edits, @p owner among them, and the slot of the script it edits on each; nil where
    /// there is none. Set by set_edited_targets.
    std::vector<entt::handle> targets;
    std::vector<hpp::uuid> target_slots;
    /// The script's object as the Inspector draws it, and its proxy, whose writes record undo steps and run
    /// OnValidate: the default rows draw through them.
    entt::meta_any* object{};
    meta_any_proxy object_proxy;
    var_info object_info;
    /// How many row segments (prefab_override_context::row_segments) name the script itself: its values' rows are
    /// named from there down, whatever row a drawer draws them from.
    size_t path_depth{};
};

/// Sets the entities the block of @p request edits: the drawn script, and on each other entity the one that stands for
/// it (script_identity). The request's owner and script are set before.
void set_edited_targets(custom_editor_request& request, std::vector<entt::handle> targets);

/// An editor window a C# OnGUI draws (EditorWindow).
struct editor_window_request
{
    /// The window type's full name: its foldouts and rows are kept by it.
    std::string type_name;
    /// The window: DrawFields draws its public fields and properties.
    dotnet::object_pinned_ptr object;
    /// The scene the window's code reaches and a Button's undo step records: the edited one, the game while playing.
    scene* target_scene{};
};

/**
 * @brief Makes @p request the script block the Inspector draws while the scope lives: the block whose values the C#
 *        drawers in its rows (PropertyDrawer) read and write. The Inspector opens it around a script's rows, whether a
 *        custom editor or the default rows draw them.
 */
class custom_editor_block_scope
{
public:
    explicit custom_editor_block_scope(const custom_editor_request& request);
    ~custom_editor_block_scope();
    custom_editor_block_scope(const custom_editor_block_scope&) = delete;
    auto operator=(const custom_editor_block_scope&) -> custom_editor_block_scope& = delete;

    /// The block drawn now, or null.
    static auto get_current() -> const custom_editor_request*;

private:
    const custom_editor_request* previous_{};
};

/// What draws a member of a script object.
enum class member_drawer
{
    /// Its default row.
    none,
    /// A C# drawer, in place of its row.
    row,
    /// A C# drawer in each element's row of its list or array; the list's own row is the default.
    elements,
};

/// What a member's row gives the rows a drawer draws for it with the member's label: its tooltip, the notes its
/// object's inspector gives it, and its label menu items, as its default row shows them.
struct custom_drawer_row
{
    std::string label;
    std::string tooltip;
    const void* notes_object{};
    std::string notes_property;
    std::function<void()> menu_items;
};

/**
 * @brief Draws the scripts whose type has a C# custom editor ([CustomEditor] on an Editor of the editor's libraries)
 *        with that editor, and the values whose type or attribute has a C# drawer ([CustomPropertyDrawer] on a
 *        PropertyDrawer) with that drawer, through the editor API's EditorHost.
 *
 * Writes through SerializedProperty and clicks of EditorGUILayout.Button are recorded, from the first until the
 * editor's or the drawer's call returns, as one undo step that records prefab overrides; the frames of one drag merge.
 * A drawer called inside an editor's call adds to the editor's step. OnValidate runs on the scripts after. While
 * playing they change the running game. An editor that throws gives way to the default rows under a note naming the
 * exception until a value changes or the libraries reload; a drawer that throws gives way to its value's default row
 * until the libraries reload. Each exception is logged once.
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
    /// What draws the member @p member of the script object type @p owner. Main thread.
    auto find_member_drawer(const dotnet::type& owner, const std::string& member) -> member_drawer;
    /**
     * @brief Draws the value at @p path of the script block drawn now (custom_editor_block_scope) with its C# drawer.
     *        @p path names the value from the script down: "stats.range", "waves[2]". Returns nothing when the value's
     *        default row draws instead: no block is drawn, the drawer's own call draws @p path (its PropertyField), or
     *        the drawer threw, which a note at the row says. Main thread.
     */
    auto draw_property(rtti::context& ctx, const std::string& path, const custom_drawer_row& row)
        -> hpp::optional<inspect_result>;
    /**
     * @brief Draws an editor window into the ImGui window open now: @p on_gui calls its C# OnGUI, whose widgets draw as
     *        the Inspector's rows. In edit mode a Button's click records the scene changes made until @p on_gui returns
     *        as one undo step named after the button; while playing nothing is recorded. The members that read an
     *        inspected script raise InvalidOperationException. Main thread.
     * @return What @p on_gui threw, logged once per text: the scopes it left open are closed and ImGui's state is
     *         restored. Nothing when it returned.
     */
    auto draw_window(rtti::context& ctx, const editor_window_request& window, const std::function<void()>& on_gui)
        -> hpp::optional<custom_editor_failure>;

    /**
     * @brief Runs @p request's custom editor once into @p layout, as the Inspector would draw it, with nothing drawn: an
     *        editor made for layouts, apart from the Inspector's, lists its widgets. A read (no press) writes nothing:
     *        the writes the editor makes through SerializedProperty are dropped. A press clicks the button
     *        layout.press names, as the Inspector's click does: in edit mode the changes made until the call returns
     *        are one undo step named after the button. A script type without a custom editor lists its default rows.
     *        Main thread.
     */
    void record_layout(rtti::context& ctx, const custom_editor_request& request, custom_editor_layout& layout);
    /**
     * @brief Runs an editor window's OnGUI once into @p layout: @p on_gui calls it, its widgets are listed, nothing is
     *        drawn, and a press clicks the button layout.press names as draw_window's click does. Main thread.
     */
    void record_window_layout(rtti::context& ctx,
                              const editor_window_request& window,
                              const std::function<void()>& on_gui,
                              custom_editor_layout& layout);
    /// The full name of the custom editor that draws the scripts of @p type; empty when none does. Main thread.
    auto get_editor_name(const dotnet::type& type) -> std::string;
    /// The C# drawers of the members of @p type: member name and drawer type full name, by member. Main thread.
    auto get_member_drawer_names(const dotnet::type& type) -> std::vector<std::pair<std::string, std::string>>;

    /// Drops the editors and drawers no Inspector drew this frame; once a frame.
    void end_frame();

private:
    struct invokers;

    using editor_failure = custom_editor_failure;

    void register_editors();
    /// Runs @p call, a C# call that makes widgets, with @p scn as the scene script code reaches: what it threw, noted
    /// under @p failure_key and logged once per text; nothing when it returned.
    auto run_noting_failure(rtti::context& ctx,
                            scene* scn,
                            const std::string& failure_key,
                            const std::function<void()>& call) -> hpp::optional<custom_editor_failure>;
    /// The default rows under a note naming what the script type's editor threw.
    auto draw_failed(rtti::context& ctx, const custom_editor_request& request, const std::string& type_name)
        -> inspect_result;
    /// Logs @p e once per text, under @p key, and returns what a note says of it: @p summary, and its whole text.
    auto note_failure(const std::string& key, const dotnet::exception& e, std::string summary) -> editor_failure;
    /// The note at a value's row saying its drawer threw, and that the default row shows.
    static void draw_drawer_failure(const std::string& path, const editor_failure& failure);

    std::unique_ptr<invokers> invokers_;
    std::vector<dotnet::assembly> libraries_;
    bool needs_registration_{};
    /// Whether an editor or a drawer may be alive in EditorHost, so end_frame has them to look at.
    bool has_live_editors_{};
    /// Whether any drawer is registered: without one, no member is looked up.
    bool has_drawers_{};
    /// Script type full name -> whether an editor draws it.
    std::map<std::string, bool> has_editor_;
    /// Object type full name, '/', member name -> what draws the member.
    std::map<std::string, member_drawer> member_drawers_;
    /// Script type full name -> what its editor threw last.
    std::map<std::string, editor_failure> failures_;
    /// Script type full name, '/', value path -> what the value's drawer threw last.
    std::map<std::string, editor_failure> drawer_failures_;
    /// The exception texts logged, once each.
    std::set<size_t> logged_failures_;
};

} // namespace unravel
