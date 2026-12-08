#pragma once

#include "custom_editors.h"

#include <editor/project/project_editor_settings.h>

#include <context/context.hpp>
#include <dotnetpp/dotnetpp.h>
#include <hpp/optional.hpp>

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace unravel
{

/**
 * @brief The C# editor windows of the editor's script libraries (EditorWindow): one window of each type, drawn as a
 *        panel that docks, tabs and undocks as the editor's own panels do, with its public fields kept per project.
 *
 * The host keeps every window the project has opened, open or closed, by type name: its title, whether it is open,
 * and its fields as the script member save writes them (project_editor_settings::script_windows). A window is made
 * when it opens and again after each load of the editor libraries: its kept fields load, then OnEnable runs. Before
 * any script library unloads, each window made gets OnDisable, its fields are kept, and it is dropped. OnGUI runs on
 * the frames its ImGui window is visible. A window first opens as a tab beside the Inspector
 * (dockspace::get_script_window_dock_id), and goes back there when a layout has no place for it.
 */
class editor_window_host
{
public:
    editor_window_host();
    ~editor_window_host();
    editor_window_host(const editor_window_host&) = delete;
    auto operator=(const editor_window_host&) -> editor_window_host& = delete;

    /// Registers the internal calls of EditorWindow and Selection; before the editor API's library loads.
    static void register_internal_calls();

    /// The editor API's library loaded: binds the calls into its WindowHost.
    void on_api_loaded(const dotnet::assembly& api);
    /// The editor API's library is about to unload: the windows are dropped by then.
    void on_api_unloading();
    /// The editor libraries loaded now, the editor's API first: window types are looked up in them by name.
    void set_libraries(std::vector<dotnet::assembly> libraries);

    /**
     * @brief Takes the windows the open project keeps, in place of any held, and makes the open ones.
     * @param are_libraries_settled Passed on to make_windows.
     */
    void open_project(rtti::context& ctx, bool are_libraries_settled);
    /// Drops every window, gives the project's editor settings their fields, and forgets them. Before the project's
    /// editor settings are saved on close, and at editor exit.
    void close_project(rtti::context& ctx);

    /**
     * @brief Makes each open window that is not made: its kept fields load, then OnEnable runs. A window whose making
     *        or OnEnable throws is closed, and the log names the exception.
     * @param are_libraries_settled Whether every editor library that will load has loaded: an open window whose type
     *        none of them holds is closed then, with one log line naming it, and its fields are kept for when the type
     *        returns. Until then it waits.
     */
    void make_windows(rtti::context& ctx, bool are_libraries_settled);
    /// Drops every window made: OnDisable runs, then its fields are kept, for the project's editor settings to take at
    /// the next store. Before any script library unloads.
    void drop_windows(rtti::context& ctx);

    /**
     * @brief Opens the window of @p type titled @p title, or brings it to the front when it is open: what GetWindow
     *        does. An empty @p title keeps the title it has; a window opened first without one takes its type's name.
     *        Main thread.
     * @return The window, or null when making it or its OnEnable threw (it stays closed, and the log names the
     *         exception), when it closed during its OnEnable, or while it or every window is being dropped.
     */
    auto open(rtti::context& ctx, const dotnet::type& type, const std::string& title) -> dotnet::object;
    /// Closes the window of @p type_name: OnDisable runs and its fields are kept. Asked while the window draws, it
    /// closes once the window's OnGUI returns; asked from its own OnDisable, the drop under way is its close.
    void close(rtti::context& ctx, const std::string& type_name);
    /// Brings the window of @p type_name to the front at its next draw.
    void focus(const std::string& type_name);
    /// The title of the window of @p type_name; empty when the project has no such window.
    auto get_title(const std::string& type_name) const -> std::string;
    /// Gives the window of @p type_name the tab title @p title, kept with the project's windows; nothing when the
    /// project has no such window.
    void set_title(rtti::context& ctx, const std::string& type_name, const std::string& title);
    /// Whether the window of @p type_name had the keyboard focus when it was last drawn.
    auto has_focus(const std::string& type_name) const -> bool;

    /// A window type of the loaded editor libraries, or a window the project keeps whose type is gone.
    struct window_info
    {
        std::string type_name;
        /// Its tab title: the one kept, else the type's name.
        std::string title;
        bool is_open{};
        /// No loaded editor library defines the type now: the project keeps its fields for when it returns.
        bool is_missing{};
    };

    /// The window types of the loaded editor libraries, then the windows the project keeps whose type is gone, each by
    /// type name. Main thread.
    auto list_windows() const -> std::vector<window_info>;
    /// The window type named @p type_name in the loaded editor libraries, the project's first; invalid when none
    /// defines it or it is no window type. Main thread.
    auto find_type(const std::string& type_name) const -> dotnet::type;

    /**
     * @brief Runs the OnGUI of the window of @p type_name once into @p layout, with nothing drawn
     *        (custom_editor_host::record_window_layout), then calls @p visit with the window. An open window uses its
     *        own object. A closed one uses an object made for the call: its kept fields load, its OnEnable runs before
     *        and its OnDisable after, and when the layout clicked a button the fields it holds then are kept. Main
     *        thread.
     * @return False with @p error set when no loaded editor library defines the window, or the object made for the
     *         call threw in its OnEnable.
     */
    auto record_layout(rtti::context& ctx,
                       custom_editor_host& custom_editors,
                       const std::string& type_name,
                       custom_editor_layout& layout,
                       const std::function<void(const dotnet::object&)>& visit,
                       std::string& error) -> bool;
    /**
     * @brief Writes fields of the window of @p type_name, as a DrawFields edit does: no undo step. @p write writes them
     *        into an object made for the call that holds the window's fields (an open window's as it holds them now),
     *        without its OnEnable, and returns whether every write took; only then are the fields it leaves kept, and
     *        an open window takes them. Main thread.
     * @return False with @p error set when no loaded editor library defines the window, or making the object threw.
     */
    auto write_fields(rtti::context& ctx,
                      const std::string& type_name,
                      const std::function<bool(dotnet::object&)>& write,
                      std::string& error) -> bool;

    /**
     * @brief Draws every open window; once a frame, after the editor's panels. Main thread.
     *
     * An open window not made yet (the editor libraries load at project open and after each build) shows a note in
     * place of its OnGUI. It stays drawn so it keeps its tab in its dock node: ImGui shows the tab of a window that
     * comes back, which would hide the tab the user had chosen.
     */
    void draw(rtti::context& ctx, custom_editor_host& custom_editors);

private:
    struct invokers;

    struct window
    {
        script_window_state state;
        dotnet::object_pinned_ptr object;
        /// The window comes to the front at its next draw.
        bool wants_focus{};
        /// The window closes once its draw ends.
        bool wants_close{};
        bool has_focus{};
        /// Its OnDisable runs: a close or a drop it asks for is the drop under way.
        bool is_dropping{};
        /// What its OnGUI threw: its body shows a note in place of OnGUI until Retry or the next load.
        hpp::optional<custom_editor_failure> failure;
    };

    auto is_window_type(const dotnet::type& type) const -> bool;
    /// A new window of @p type holding the fields @p fields keeps, its OnEnable not run. Throws what making it threw.
    auto make_object(rtti::context& ctx, const dotnet::type& type, const std::string& fields) -> dotnet::object;
    /// Makes @p entry's window of @p type: its kept fields load, then OnEnable. False when either threw.
    auto make(rtti::context& ctx, window& entry, const dotnet::type& type) -> bool;
    /// The entry of the window of @p type, made with its title when the project has none.
    auto get_entry(const dotnet::type& type) -> window&;
    /// OnDisable, then the fields are kept, and the window is dropped.
    void drop(rtti::context& ctx, window& entry);
    void close_now(rtti::context& ctx, window& entry);
    void draw_window(rtti::context& ctx, custom_editor_host& custom_editors, window& entry);
    /// The note in place of the OnGUI of an open window not made yet: the editor libraries load, or the last build of
    /// one failed.
    static void draw_waiting(rtti::context& ctx);
    /// The note in place of a window's OnGUI that threw, with a Retry button.
    static void draw_failure(window& entry);
    /// Runs @p run with the scene editor scripts reach as the scene script code reaches.
    static void run_in_window_scene(rtti::context& ctx, const std::function<void()>& run);
    /// Gives the project's editor settings the windows, and writes the settings when @p write_file.
    void store(rtti::context& ctx, bool write_file) const;

    std::unique_ptr<invokers> invokers_;
    std::vector<dotnet::assembly> libraries_;
    /// The windows the project has opened, by type name.
    std::map<std::string, window> windows_;
    /// The type names logged as gone, once each until they return.
    std::set<std::string> reported_missing_;
    /// Whether the windows are being drawn: a close waits for the draw to end.
    bool is_drawing_{};
    /// Whether the windows are being dropped: an OnDisable that opens a window opens none.
    bool is_dropping_{};
};

} // namespace unravel
