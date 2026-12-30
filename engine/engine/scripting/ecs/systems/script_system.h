#pragma once
#include <engine/ecs/scene_load_queue.h>
#include <engine/engine_export.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/scripting/ecs/components/script_component.h>

#include <engine/threading/threader.h>

#include <base/basetypes.hpp>
#include <cmd_line/parser.h>
#include <context/context.hpp>
#include <engine/frame_times.h>
#include <filesystem/filesystem.h>
#include <hpp/span.hpp>

#include <dotnetpp/dotnetpp.h>

#include <functional>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <variant>

namespace unravel
{

class asset_manager;

struct script_memory_counters;

struct script_system
{
    /// Builds the script library named library into output (flags: script_library::compilation_flags).
    using library_builder =
        std::function<bool(asset_manager& am, const std::string& library, const fs::path& output, uint32_t flags)>;

    /**
     * @brief A script library besides the engine's and the app's, which the script system builds as it builds those:
     *        a host's own tool scripts. Whoever registers one loads it.
     */
    struct library_desc
    {
        /// The library's name: its file is <name>-script.dll.
        std::string name;
        /// The protocol its scripts and its compiled file live in.
        std::string protocol;
        /// When set, the library takes the protocol's scripts under a folder of this name, at any depth, and the
        /// protocol's own library leaves them out.
        std::string folder;
        /// The libraries it is built against.
        std::vector<std::string> references;
    };
    /// Adds a library to build, or replaces the one of the same name. Before any build of it.
    static void register_library(library_desc desc);
    /// The protocol @p library's scripts and compiled file live in: its own name for the engine's and the app's.
    static auto get_library_protocol(const std::string& library) -> std::string;
    /// The libraries @p library is built against: the engine's for the app's.
    static auto get_library_references(const std::string& library) -> std::vector<std::string>;
    /// The library the script at @p key is built into: a registered library that takes the folder it is in, else
    /// its protocol's.
    static auto get_script_library(const std::string& key) -> std::string;
    /// The keys of the scripts the asset manager holds for @p library.
    static auto get_library_scripts(asset_manager& am, const std::string& library) -> std::vector<std::string>;

    /**
     * @brief Installs what builds script libraries. The engine owns no compiler: a host that builds
     *        scripts from their sources installs its builder before the engine's systems initialize,
     *        and a host without one (the player) only loads libraries built beforehand. Scripts
     *        need the .NET SDK where a builder is installed, and the runtime alone elsewhere.
     */
    static void set_library_builder(library_builder builder);
    /**
     * @brief Builds a protocol's script library into @p output, apart from the library this host loads and
     *        from the mode its scripts run in: a deploy ships a build of its own. Runs on the calling thread.
     * @return False when the build failed or no builder is installed. A protocol without scripts builds
     *         no library and succeeds.
     */
    static auto build_library_to(asset_manager& am, const std::string& protocol, const fs::path& output, bool debug)
        -> bool;
    /// Queues a build of @p library. One whose references are queued or building waits for them.
    static void set_needs_recompile(const std::string& library, bool now = false);
    static auto get_script_debug_mode() -> bool;
    static void set_script_debug_mode(bool debug);
    static auto get_lib_name(const std::string& library) -> std::string;
    static auto get_lib_data_key(const std::string& library) -> std::string;
    static auto get_lib_temp_compiled_key(const std::string& library) -> std::string;
    static auto get_lib_compiled_key(const std::string& library) -> std::string;
    /// Copies one library dll with its pdb/mdb/xml. A companion the source lacks is removed at the destination.
    /// The dll keeps its write time, so a build that uses it sees whether it is still the same.
    /// @return False when the dll could not be copied: nothing changed then.
    static auto copy_library_file(const fs::path& from, const fs::path& to) -> bool;
    /// Moves a compiled library with its parts (get_library_part_file), each dll with its pdb/mdb/xml. A part or a
    /// companion the source lacks is removed at the destination, so a dll never sits beside another build's parts or
    /// symbols. When a dll cannot be copied, the library at the destination stays as it was.
    /// @return True when every dll was copied.
    static auto copy_compiled_lib(const fs::path& from, const fs::path& to) -> bool;
    /// Removes a compiled library and its parts, each dll with its pdb/mdb/xml.
    static void remove_compiled_lib(const fs::path& lib);
    /**
     * @brief The file of the part @p part of the library at @p lib: "app.kit-script.dll" beside "app-script.dll".
     *
     * A library can be built as several assemblies: its own, and one for each part, whose scripts cannot use the
     * library's own. They are built, moved and loaded together. A library with parts always has its own assembly.
     */
    static auto get_library_part_file(const fs::path& lib, const std::string& part) -> fs::path;
    /// The files of the parts of the library at @p lib, by name.
    static auto find_library_parts(const fs::path& lib) -> std::vector<fs::path>;
    /// The files of the library at @p lib: its own, then its parts. None of them needs to exist.
    static auto get_library_files(const fs::path& lib) -> std::vector<fs::path>;
    /// Whether @p file is named as the library at @p lib, one of its parts, or the pdb/mdb/xml of either.
    static auto is_library_file(const fs::path& lib, const fs::path& file) -> bool;
    /**
     * @brief The folder beside the library at @p lib that holds the project's .NET libraries its scripts use:
     *        "app-plugins" for "app-script.dll". Assets have their compiled files in such a folder too, when the project
     *        has one of the name: only a file with a library's extension is one of these.
     */
    static auto get_plugin_folder(const fs::path& lib) -> fs::path;
    /// The folder in get_plugin_folder that holds the native libraries.
    static auto get_native_plugin_folder(const fs::path& lib) -> fs::path;
    /// Whether @p file is a library in a folder named as a plugin folder of the library at @p lib.
    static auto is_plugin_file(const fs::path& lib, const fs::path& file) -> bool;
    /// Lets the assemblies of @p domain find the .NET and the native libraries of the library at @p lib.
    static void add_plugin_search_paths(const dotnet::domain& domain, const fs::path& lib);
    /// Loads the library at @p lib with its parts into @p domain, after the project's .NET libraries its scripts use.
    /// @return Its own assembly, then the parts'.
    static auto load_library(const dotnet::domain& domain, const fs::path& lib) -> std::vector<dotnet::assembly>;
    static auto is_debugger_attached() -> bool;
    /// Logs an exception as an error at the script line it came from, where its stack trace names one.
    /// @param context What failed, written before the exception; may be empty.
    static void log_exception(const dotnet::exception& e,
                              const std::string& context = {},
                              const hpp::source_location& loc = hpp::source_location::current());
    /// Logs what a call into @p script threw, naming the script and the entity @p owner it is on.
    static void log_script_exception(const dotnet::exception& e,
                                     const dotnet::object& script,
                                     const entt::handle& owner,
                                     const hpp::source_location& loc = hpp::source_location::current());
    static auto find_dotnet_paths(const rtti::context& ctx) -> dotnet::compiler_paths;

    script_system(rtti::context& ctx, cmd_line::parser& parser);

    auto init(rtti::context& ctx, const cmd_line::parser& parser) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    void set_debug_config(const std::string& address, uint32_t port, uint32_t loglevel);

    auto load_engine_domain(rtti::context& ctx, bool recompile) -> bool;
    void unload_engine_domain();

    /// Loads the app scripts' domain. With @p recompile the library is built first, unless this
    /// process already built it from the sources as they are now.
    auto load_app_domain(rtti::context& ctx, bool recompile) -> bool;
    void unload_app_domain();
    /// Whether the app scripts' domain is loaded: a project is open, with or without scripts.
    auto is_app_domain_loaded() const -> bool;

    /**
     * @brief Moves the last successful build of @p library to its compiled key, where its domain loads it from, and
     *        counts a new install when there was one: the libraries built against it are out of date from then on.
     * @return The library's compiled file, which does not exist when the library has no scripts.
     */
    auto install_library(const std::string& library) -> fs::path;

    /**
     * @brief Lists the commands of @p assemblies with the loaded libraries' (get_script_commands): the menu items of a
     *        library another system loads. No assembly takes the library's away again. Main thread.
     */
    void set_command_library(const std::string& library, std::vector<dotnet::assembly> assemblies);

    /// The script components an entity can take: the app's, then the engine's (the samples) that no
    /// app type of the same name shadows.
    auto get_all_scriptable_components() const -> const std::vector<dotnet::type>&;
    auto get_scriptable_component_base_type() const -> dotnet::type;
    auto get_engine_assembly() const -> dotnet::assembly;

    /**
     * @brief Searches the public scripting API - the engine's types and the game's - for every word
     * of @p query in type and member names and documentation.
     * @param limit Maximum number of results, 0 for the default.
     * @return A count line, then one result per line: the member, its C# signature and summary.
     */
    auto search_api(const std::string& query, int limit) const -> std::string;

    /**
     * @brief Describes one scripting API type: its declaration and every public member with its
     * C# signature and summary.
     * @param type_name Full or short type name, case-insensitive.
     */
    auto describe_api_type(const std::string& type_name) const -> std::string;

    /// Blittable frame payloads for the managed SystemManager hooks (layouts
    /// mirror the managed UpdateInfo structs).
    struct frame_update_data
    {
        float time{};
        float delta_time{};
        float time_scale{};
        uint64_t frame_count{};
        float unscaled_delta_time{};
        float realtime_since_startup{};
        float fixed_delta_time{};
    };

    struct fixed_update_data
    {
        float fixed_delta_time{};
    };

    /// Blittable UI event payload for UIEventManager.InternalDispatchPayload (layout mirrors the
    /// managed UIEventPayload). Strings travel as separate arguments.
    struct ui_event_payload
    {
        int64_t native_event{};
        int64_t target_handle{};
        int64_t current_handle{};
        /// Element an event refers to besides its target: the dragged element of drag events.
        int64_t related_handle{};
        int32_t kind{};
        int32_t phase{};
        int32_t is_capture_listener{};
        int32_t button{-1};
        int32_t key_code{};
        /// Bits: 1 ctrl, 2 shift, 4 alt, 8 meta.
        int32_t modifiers{};
        int32_t click_count{};
        float x{};
        float y{};
        float delta_x{};
        float delta_y{};
        float value{};
        float min_value{};
        float max_value{};
        float step{};
    };

    using ui_dispatch_signature =
        void(ui_event_payload, std::string, std::string, std::string, std::string);

    // UIDataModels callbacks: a model node is a managed id; a child id carries its kind in the low bits.
    using ui_model_event_signature = void(entt::entity, std::string, std::string, std::string, ui_event_payload,
                                          std::string, std::string, std::string, std::string);
    using ui_inline_event_signature =
        void(entt::entity, std::string, ui_event_payload, std::string, std::string, std::string, std::string);

    /// Cached engine-assembly types/methods. Valid between load_engine_domain
    /// and unload_engine_domain.
    struct engine_script_cache
    {
        dotnet::type update_manager_type;
        dotnet::type script_system_type;
        dotnet::type component_type;
        dotnet::type script_component_type;
        dotnet::type ui_event_manager_type;

        // SystemManager frame hooks
        dotnet::method begin_frame_method;
        dotnet::method update_method;
        dotnet::method fixed_update_method;
        dotnet::method late_update_method;

        // Frame-hook invokers, constructed (and signature-checked) once per
        // engine domain load; building one per frame costs bridge round-trips
        // for the signature validation alone. Default-constructed instances
        // are invalid until load_engine_domain assigns them.
        dotnet::method_invoker<void(frame_update_data)> begin_frame_invoker;
        dotnet::method_invoker<void(frame_update_data)> update_invoker;
        dotnet::method_invoker<void(fixed_update_data)> fixed_update_invoker;
        dotnet::method_invoker<void()> late_update_invoker;
        /// What the script thread allocated and how often the garbage collector ran, since the runtime started.
        dotnet::method_invoker<int64_t()> allocated_bytes_invoker;
        dotnet::method_invoker<int64_t()> gc_collections_invoker;
        /// Tells the scripts whether the profiler records, and what they were told last.
        dotnet::method_invoker<void(int32_t)> set_profiling_invoker;
        bool is_profiling{};
        // SystemManager play hooks: awaited script code resumes in the frame loop between them.
        dotnet::method_invoker<void()> begin_play_invoker;
        dotnet::method_invoker<void()> end_play_invoker;
        dotnet::method_invoker<void(int32_t)> application_pause_invoker;

        // Component / ScriptComponent lifecycle (resolved once per engine domain)
        dotnet::method set_entity_method;
        dotnet::method on_create_method;
        dotnet::method on_enable_method;
        dotnet::method on_disable_method;
        dotnet::method on_start_method;
        dotnet::method on_destroy_method;
        dotnet::method on_sensor_enter_method;
        dotnet::method on_sensor_exit_method;
        dotnet::method on_collision_enter_method;
        dotnet::method on_collision_exit_method;
        dotnet::method on_joint_break_method;
        // ScriptComponent.internal_n2m_on_destructible_break(entity, position, velocity, mass, volume, pieces)
        dotnet::method on_destructible_break_method;
        // ScriptComponent.internal_n2m_on_particle_events / _hits(emitter, events)
        dotnet::method on_particle_events_method;
        dotnet::method on_particle_hits_method;
        // ScriptComponent.internal_n2m_on_animation_event(name, string, float, int, layer, weight, clip, clip name)
        dotnet::method on_animation_event_method;
        // ScriptComponent.internal_n2m_on_animation_state(entity, entered, layer, state, tag)
        dotnet::method on_animation_state_method;
        // ScriptComponent.internal_n2m_on_root_motion(entity, move, turn)
        dotnet::method on_root_motion_method;
        // ScriptComponent.internal_n2m_invoke(method name, encoded arguments) -> JSON, for tools
        dotnet::method invoke_method;
        // ScriptComponent.internal_n2m_draw_gizmos(selected): OnDrawGizmos, or OnDrawGizmosSelected when not 0
        dotnet::method_invoker<void(int32_t)> draw_gizmos_invoker;
        // ScriptComponent.internal_n2m_validate() -> its warnings, "note	<member>	<message>" lines
        dotnet::method_invoker<std::string()> validate_invoker;
        // ScriptComponent.internal_n2m_run_command(method) -> "result\t<JSON>" or "refused\t<message>"
        dotnet::method_invoker<std::string(std::string)> run_command_invoker;
        // ScriptCommands.internal_n2m_list(library type, doc paths) -> the commands, one per line
        dotnet::method_invoker<std::string(dotnet::type, std::string)> list_commands_invoker;
        // ScriptCommands.internal_n2m_run_menu_item(library type, type name, method, entity ids) -> as run_command
        dotnet::method_invoker<std::string(dotnet::type, std::string, std::string, std::string)> run_menu_item_invoker;

        // UIEventManager.InternalDispatchPayload(payload, event type, target id, current id, text)
        dotnet::method ui_dispatch_method;
        dotnet::method_invoker<ui_dispatch_signature> ui_dispatch_invoker;

        // UIDataModels: values of bound data model variables, model events, transforms, inline handlers
        dotnet::type ui_data_models_type;
        dotnet::method_invoker<std::string(int64_t)> ui_model_get_invoker;
        dotnet::method_invoker<void(int64_t, std::string)> ui_model_set_invoker;
        dotnet::method_invoker<int32_t(int64_t)> ui_model_size_invoker;
        dotnet::method_invoker<int64_t(int64_t, std::string, int32_t)> ui_model_child_invoker;
        dotnet::method_invoker<ui_model_event_signature> ui_model_event_invoker;
        dotnet::method_invoker<std::string(entt::entity, std::string, std::string)> ui_model_transform_invoker;
        dotnet::method_invoker<ui_inline_event_signature> ui_inline_event_invoker;
        // UIDataModels.internal_n2m_describe(owner, model, max depth, max items) -> JSON
        dotnet::method_invoker<std::string(entt::entity, std::string, int32_t, int32_t)> ui_model_describe_invoker;
    };

    auto get_cache() const -> const engine_script_cache&
    {
        return cache_;
    }

    /**
     * @brief The data models scripts bound for @p owner's UI document, as JSON: variables with their
     * current values, event and transform names (see UIDataModels.internal_n2m_describe).
     * @param model One model's name, or empty for all of them.
     * @param max_depth Levels of nested objects and lists to expand.
     * @param max_items Entries of a list to include.
     * @return {"models":[...]}; an empty list when no script bound a model, null when scripts are not loaded.
     */
    auto describe_ui_models(entt::entity owner, const std::string& model, int max_depth, int max_items) const
        -> std::string;

    /// An argument for invoke_script_method: a flag, an integer, a number, text, or numbers that
    /// fill a vector or colour parameter.
    using script_argument = std::variant<bool, int64_t, double, std::string, std::vector<double>>;

    /**
     * @brief Runs a public instance method of a script by name, for tools. The arguments convert to
     * the method's parameter types; missing trailing ones take their defaults (see
     * ScriptComponent.internal_n2m_invoke).
     * @return {"result":value} or {"error":"message"} as JSON; null when scripts are not loaded.
     */
    auto invoke_script_method(const dotnet::object& script,
                              const std::string& method,
                              const std::vector<script_argument>& arguments) const -> std::string;

    /// Callbacks a script type may override, as bits (get_script_hooks). What one costs - finding what to tell, handing
    /// it to C# - is paid only for scripts that override it.
    struct script_hook
    {
        /// OnDrawGizmos, called on the scripts of every active entity. This one and the next two are called while
        /// scenes are authored, never in a deployed game.
        static constexpr int draw_gizmos = 1;
        /// OnDrawGizmosSelected, called on the scripts of the selected entities.
        static constexpr int draw_gizmos_selected = 2;
        /// OnValidate, called after the script's values change.
        static constexpr int validate = 4;
        /// OnCollisionEnter and the ones after it: contacts (script_component::update_marks).
        static constexpr int collision_enter = 8;
        static constexpr int collision_exit = 16;
        static constexpr int sensor_enter = 32;
        static constexpr int sensor_exit = 64;
        /// OnAnimationStateEnter and OnAnimationStateExit: the states of a controller.
        static constexpr int animation_state_enter = 128;
        static constexpr int animation_state_exit = 256;
        /// OnRootMotion, which takes the root motion from the engine.
        static constexpr int root_motion = 512;
    };

    /// What draw_gizmos is asked to call in a frame.
    struct gizmo_draw_request
    {
        /// Call OnDrawGizmos on the scripts of every active entity.
        bool all_objects{};
        /// Call OnDrawGizmosSelected on the scripts of the selected entities.
        bool selected_objects{};
        /// The selected entities of the scene.
        hpp::span<const entt::entity> selected;
        /// Changes whenever the user edits a scene: a hook that threw is called again after an edit.
        uint64_t edit_revision{};
    };

    /**
     * @brief Calls the gizmo hooks of @p scn's scripts once a frame. The shapes they draw with Gizmos
     * replace the gizmos of the frame before (debug_draw_list::begin_gizmo_pass); with neither hook asked for, the
     * gizmos are dropped. Only the scripts of active entities whose type overrides a hook are called. A hook that
     * throws is logged once and skipped until the user edits a scene, play starts or the scripts reload. Main thread;
     * a deployed game never calls it.
     */
    void draw_gizmos(scene& scn, const gizmo_draw_request& request);

    /// Whether the scripts of @p scn run: the game plays, past its splash, and it is the game's scene. They still do
    /// while the game is paused, when nothing calls them.
    static auto runs_scripts_of(const rtti::context& ctx, const scene& scn) -> bool;

    /// The callbacks @p type overrides (script_hook bits), 0 for a type that is not a script component.
    auto get_script_hooks(const dotnet::type& type) const -> int;
    /// The callbacks @p script overrides, kept in its state from the first time on.
    auto get_script_hooks(const script_component::script_object& script) const -> int;

    /**
     * @brief Turns on the marks validate_marked_scripts reads: where scripts are validated, a load of a script's values
     * marks the script. Off in a deployed game, where nothing is marked.
     */
    static void set_validation_enabled(bool enabled);
    /// Marks @p script as having had its values loaded, for validate_marked_scripts; nothing while validation is off.
    static void mark_for_validation(const script_component::script_object& script);

    /**
     * @brief Runs OnValidate of @p script, a script of @p owner, after the script's values were changed:
     * in the scene @p owner belongs to, which the script's code then reaches. Keeps the warnings it gives in the
     * script's state (field_notes) and logs an exception once. Nothing when the script's type does not override
     * OnValidate or the scripts are not loaded. Main thread.
     */
    void validate_script(entt::handle owner, const script_component::script_object& script);

    /// The scene whose registry holds @p owner, or null.
    static auto find_owner_scene(const entt::handle& owner) -> scene*;
    /**
     * @brief Runs @p run with @p scn as the scene script code reaches (get_script_scene): a script's authoring code
     * runs in the scene the script belongs to, an open prefab's say. Main thread.
     */
    void run_in_script_scene(scene& scn, const std::function<void()>& run);

    /**
     * @brief Runs OnValidate of the scripts whose values were loaded since the last call (mark_for_validation), in
     * every scene: a scene or prefab opened, values pasted or put back, the scripts reloaded. Free when nothing was
     * loaded. While the game runs, the loads are the game's own and are dropped. Main thread.
     */
    void validate_marked_scripts();

    /// The two kinds of command a script library declares for menus (ContextMenuAttribute, MenuItemAttribute).
    enum class script_command_kind
    {
        /// A method of a script component, run on each target entity's script of that type: a [ContextMenu] method,
        /// or the method a [ContextMenuItem] of one of its members names (script_command::member).
        context_menu,
        /// A static method, run once with the selected entities when it takes them.
        menu_item
    };

    /// A command a script library declares for menus (ScriptCommands.cs).
    struct script_command
    {
        script_command_kind kind{script_command_kind::context_menu};
        /// "Type.Method", unique among the commands.
        std::string id;
        /// The full name of the type that declares a menu item, or of the script type a context menu command runs on.
        std::string type_name;
        std::string method;
        /// The text in a menu and the name of the undo step: a context menu's label, a menu item's last path segment.
        std::string label;
        /// A menu item's path, "Menu/Submenu/Item"; empty for a context menu command.
        std::string path;
        /// The method's XML documentation summary; empty when it has none.
        std::string summary;
        /// A menu item that takes the selected entities.
        bool takes_selection{};
        /// A context menu command also shown as a button at the end of its script's Inspector block.
        bool show_as_button{};
        /// For a [ContextMenuItem], the script member whose Inspector row lists it in its menu; empty for a command of
        /// the script's settings menu and for a menu item.
        std::string member;
        /// A menu item's order within its menu: lower first.
        int priority{};
        /// The script type of a context menu command; for a menu item, a type of the library that declares it.
        dotnet::type type;
        /// A menu item's type as reflection names it, nested types with '+'.
        std::string reflection_type_name;
    };

    /// The commands of the loaded script libraries, and why methods marked as commands are not among them.
    struct script_command_list
    {
        std::vector<script_command> commands;
        /// One sentence for each method marked as a command whose shape is not a command's.
        std::vector<std::string> warnings;
    };

    /**
     * @brief The commands the loaded script libraries declare: the game's, then the engine's. A context menu command
     * is listed under each script type an entity can take (get_all_scriptable_components) that has it, the ones it
     * inherits included. Listed on the first call after the libraries load, when each warning that the list before
     * did not have is logged once; empty while scripting is not loaded. Main thread.
     */
    auto get_script_commands() const -> const script_command_list&;

    /// What a run of a command returned.
    struct script_command_run
    {
        /// The method's return value as JSON: null for a void method and for a failed run.
        std::string result{"null"};
        /// Why the run failed, one sentence naming the script line an exception came from; empty when it did not.
        std::string error;
        /// The script file and line the exception came from, when it names them.
        std::string error_file;
        int error_line{};
    };

    /**
     * @brief Runs a command once, with @p scn as the scene its code reaches through entity ids and finds.
     * @param script For a context menu command, the script of the command's type to run it on.
     * @param selection For a menu item that takes the selection, the selected entities of @p scn.
     * An exception the command throws is logged with its script line and returned as the error. Main thread.
     */
    auto run_script_command(const script_command& command,
                            scene& scn,
                            const dotnet::object& script,
                            hpp::span<const entt::entity> selection) -> script_command_run;

    /// Changes whenever a script library loads or unloads: the commands and the cached types of the libraries change
    /// with it.
    auto get_libraries_version() const -> uint64_t;

    /// Whether the engine's script library is loaded, so commands and hooks can run.
    auto is_scripting_loaded() const -> bool;

    /**
     * @brief The scene running script code reaches through entity ids and finds: the game scene, or while
     * draw_gizmos calls the hooks of another scene (an open prefab), run_script_command runs a command or
     * validate_script runs OnValidate there, that scene. Main thread.
     */
    auto get_script_scene() const -> scene&;

    /// The scene switches and reloads scripts asked for that wait for their turn on the script queue. The end of play
    /// forgets them. Main thread.
    auto get_scene_loads() -> scene_load_queue&;

    auto get_type_by_fullname(const std::string& fullname) const -> dotnet::type;
    auto get_type(const std::string& name_space, const std::string& name) const -> dotnet::type;

    /**
     * @brief The source file a script type is declared in: the path its
     * ScriptSourceFile attribute records, else the file its library's debug symbols name, else
     * its library's only script named after it. Main thread.
     * @return The path, or empty when no file is known (always in a deployed game).
     */
    auto get_script_source_file(const dotnet::type& type) const -> fs::path;

    auto is_create_called() const -> bool;
    auto is_update_called() const -> bool;
    void wait_for_jobs_to_finish(rtti::context& ctx);
    auto has_compilation_errors() const -> bool;
    /// True until a source edit's build is in use: while the build is queued or running, and
    /// after it succeeds until its library is loaded - the reload comes a frame or more
    /// later, and the new types are not there before. Main thread.
    auto is_build_pending(const std::string& protocol) const -> bool;

    void on_sensor_enter(entt::handle sensor, entt::handle other, const std::vector<manifold_point>& manifolds);
    void on_sensor_exit(entt::handle sensor,
                        entt::handle other,
                        const std::vector<manifold_point>& manifolds,
                        contact_end_reason reason);

    void on_collision_enter(entt::handle a, entt::handle b, const std::vector<manifold_point>& manifolds);

    /**
     * @brief Tells the scripts on a broken joint's entity and on its two bodies, each once.
     */
    void on_joint_break(entt::handle joint,
                        entt::handle body_a,
                        entt::handle body_b,
                        const math::vec3& force,
                        const math::vec3& torque);

    /**
     * @brief Tells the scripts on a destructible's entity that a part broke off it.
     */
    void on_destructible_break(entt::handle destructible, const destructible_break& record);

    /**
     * @brief Dispatches a collision exit to both participants.
     * @param reason Stated relative to @p a. @p b receives the mirrored reason.
     */
    void on_collision_exit(entt::handle a,
                           entt::handle b,
                           const std::vector<manifold_point>& manifolds,
                           contact_end_reason reason);

    /**
     * @brief Called when a physics component is created.
     * @param r The registry containing the component.
     * @param e The entity associated with the component.
     */
    static void on_create_component(entt::registry& r, entt::entity e);
    static void on_create_active_component(entt::registry& r, entt::entity e);

    /**
     * @brief Called when a script component is loaded.
     * @param r The registry containing the component.
     * @param e The entity associated with the component.
     */
    static void on_load_component(entt::registry& r, entt::entity e);

    /**
     * @brief Called when a physics component is destroyed.
     * @param r The registry containing the component.
     * @param e The entity associated with the component.
     */
    static void on_destroy_component(entt::registry& r, entt::entity e);
    static void on_destroy_active_component(entt::registry& r, entt::entity e);


    /**
     * @brief Called when playback begins.
     * @param ctx The context for the playback.
     */
    void on_play_begin(rtti::context& ctx);
    void on_play_begin(hpp::span<const entt::handle> entities);
    void on_play_begin(entt::registry& entities);

    /// The assembly's script component types an entity can take: the ones that are not abstract.
    auto get_addable_script_component_types(const dotnet::assembly& assembly) const -> std::vector<dotnet::type>;

    /// True when the last build of @p library succeeded, in @p debug mode, from sources with no change queued or
    /// saved since it read them, against the installs of its references that are in place now, and the library is
    /// still there.
    static auto is_library_current(rtti::context& ctx, const std::string& library, bool debug) -> bool;

private:
    /**
     * @brief Sets the managed Time to this frame's values while play runs, before any system runs script code.
     * @param ctx The context for the frame.
     * @param times The frame's times.
     */
    void on_frame_begin(rtti::context& ctx, const frame_times& times);

    /**
     * @brief Updates the physics system for each frame.
     * @param ctx The context for the update.
     * @param times The frame's times.
     */
    void on_frame_update(rtti::context& ctx, const frame_times& times);
    void on_frame_fixed_update(rtti::context& ctx, delta_t dt);
    void on_frame_late_update(rtti::context& ctx, const frame_times& times);

    /**
     * @brief Called when playback ends.
     * @param ctx The context for the playback.
     */
    void on_play_end(rtti::context& ctx);

    /**
     * @brief Called when playback is paused.
     * @param ctx The context for the playback.
     */
    void on_pause(rtti::context& ctx);

    /**
     * @brief Called when playback is resumed.
     * @param ctx The context for the playback.
     */
    void on_resume(rtti::context& ctx);

    /// The application goes into the background (a phone's home button, a browser tab hidden): every enabled script
    /// that has started gets OnApplicationPause(true), while the platform still lets the game save.
    void on_app_enter_background(rtti::context& ctx);
    /// The application comes back: every enabled script that has started gets OnApplicationPause(false).
    void on_app_enter_foreground(rtti::context& ctx);
    /// Calls OnApplicationPause(@p paused) on every enabled script that has started while a game runs.
    void invoke_application_pause(rtti::context& ctx, bool paused);

    auto bind_internal_calls(rtti::context& ctx) -> bool;

    /// Tells the scripts when the profiler starts or stops recording: until then their scopes cost them a flag.
    void update_script_profiling();

    /// What the profiler reads once per recorded frame, on the script thread.
    auto read_script_memory() -> script_memory_counters;

    /// Lists the script components of the app's assemblies.
    void append_app_scriptable_component_types();

    /// Lists the engine's script components after the app's, leaving out the ones an app type shadows.
    void append_engine_scriptable_component_types();

    /// A loaded script library's files, for get_script_source_file. Its symbols are read on the
    /// first lookup after it loads.
    struct library_sources
    {
        /// The library's file and its parts'.
        std::vector<fs::path> files;
        std::vector<fs::path> scripts;
        bool are_symbols_read{};
        std::unordered_map<std::string, fs::path> files_by_type;
    };

    /// Records the protocol's loaded library and its script files. Only where scripts are built from their sources.
    void gather_library_sources(rtti::context& ctx, const std::string& protocol);
    void forget_library_sources(const std::string& protocol);
    /// The sources of the library @p type comes from, or null when that library is not recorded.
    auto find_library_sources(const dotnet::type& type) const -> library_sources*;
    /// Fills files_by_type from the library's symbols (see ScriptSources.internal_n2m_read).
    void read_library_symbols(library_sources& sources) const;

    /// Schedules the queued library builds once a check is due. @p emit_callback announces each finished build
    /// (on_script_recompile); while @p game_libraries_wait, the engine's and the game's libraries stay queued.
    void check_for_recompile(rtti::context& ctx, delta_t dt, bool emit_callback, bool game_libraries_wait = false);

    /// Lists the commands of the loaded libraries (get_script_commands).
    auto collect_script_commands() const -> script_command_list;

    /// Calls @p hook (a script_hook gizmo bit) on the scripts of gizmo_entities_ in @p registry that override it.
    void call_gizmo_hook(entt::registry& registry, int hook);
    /// Calls @p hook on @p comp's scripts that override it and did not throw since the gizmo epoch began.
    void draw_script_gizmos(const script_component& comp, int hook);
    /// Logs that @p hook of @p script threw: once for each exception, until play starts or the scripts reload.
    void log_gizmo_failure(const dotnet::object& script, int hook, const dotnet::exception& e);
    /// Reads an OnValidate run's answer (ScriptComponent.internal_n2m_validate) of a script of @p type_name into its
    /// warnings, logging once each warning about a member the script does not have.
    auto read_field_notes(const std::string& answer, const std::string& type_name)
        -> std::vector<script_component::field_note>;

    /// True while a scheduled build of @p protocol's library should wait for script files that are still on their
    /// way to the asset manager; false once they all arrived or the wait ran out.
    auto is_waiting_for_sources(rtti::context& ctx, const std::string& protocol) -> bool;
    /// True while a library @p library is built against is in @p scheduled, queued, building or built and not yet
    /// installed: its build would read the reference's last installed build instead of the one coming.
    auto is_waiting_for_references(const std::string& library, const std::vector<std::string>& scheduled) const -> bool;

    /**
     * @brief Delivers the animation events every player recorded this frame to the scripts on the
     * animated entity (or, when it has none, its nearest ancestor with scripts).
     *
     * Runs on the main thread: players record events on the pool threads the animation system
     * runs on, and managed code must not be entered from there.
     */
    void dispatch_animation_events(scene& scn);

    /**
     * @brief Delivers the particle events the particle system holds for scripts: an emitter's events to the scripts
     * on its entity (or, when it has none, its nearest ancestor with scripts), and, where the emitter asks for it, its
     * collisions to the scripts of each entity whose colliders were touched (or its nearest ancestor with scripts),
     * in one call an emitter.
     *
     * Runs on the main thread, a frame after the particles' update recorded them.
     */
    void dispatch_particle_events(scene& scn);

    auto create_compilation_job(rtti::context& ctx, const std::string& protocol, bool debug) -> tpp::job_future<bool>;


    /// True until the last build scheduled for the protocol's library has finished.
    auto is_compiling(const std::string& protocol) const -> bool;
    void wait_for_compilation_jobs();

    ///< Sentinel value to manage shared resources.
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);

    delta_t time_since_last_check_{};

    dotnet::debugging_config debug_config_;
    std::unique_ptr<dotnet::domain> domain_;

    engine_script_cache cache_;

    std::unique_ptr<dotnet::domain> app_domain_;

    struct app_script_cache
    {
        std::vector<dotnet::type> scriptable_component_types;
        /// The assemblies of the game's library, its own first, when it loaded without compilation errors.
        std::vector<dotnet::assembly> assemblies;
    } app_cache_;

    /// Rises at every load and unload of a script library (get_libraries_version).
    uint64_t libraries_version_{1};
    /// The libraries other systems load whose commands are listed too (set_command_library).
    std::map<std::string, std::vector<dotnet::assembly>> command_libraries_;
    /// The context the library events are raised in; set by init.
    rtti::context* ctx_{};
    /// get_script_commands's list, and the libraries version it was listed at.
    mutable script_command_list commands_;
    mutable uint64_t commands_version_{};
    /// The warnings of the list before, so a load that lists the same ones logs nothing.
    mutable std::vector<std::string> logged_command_warnings_;

    /// Loaded libraries' sources by protocol.
    mutable std::map<std::string, library_sources> library_sources_;
    /// get_script_source_file's answers by type handle; a handle is valid while its library is loaded.
    mutable std::unordered_map<const void*, fs::path> source_files_by_type_;
    /// get_script_hooks's answers by type handle, kept while the libraries stay loaded.
    mutable std::unordered_map<const void*, int> script_hooks_by_type_;
    /// Rises when the hooks that threw are called again: after an edit, at play start.
    uint64_t gizmo_epoch_{1};
    /// The edit revision draw_gizmos saw last.
    uint64_t gizmo_edit_revision_{};
    /// The exceptions of gizmo hooks logged since play started or the scripts loaded, by their text.
    std::unordered_set<size_t> logged_gizmo_failures_;
    /// The exceptions and the warnings about members a script lacks that OnValidate runs logged since the scripts
    /// loaded, by their text.
    std::unordered_set<size_t> logged_validation_problems_;
    /// The entities whose gizmo hooks are called now.
    std::vector<entt::entity> gizmo_entities_;
    /// The scene whose gizmo hooks, command or OnValidate run now, or null (get_script_scene).
    scene* script_scene_{};
    /// See get_scene_loads.
    scene_load_queue scene_loads_;

    enum class call_progress
    {
        not_called,
        started,
        finished
    };

    call_progress create_call_{call_progress::not_called};
    bool is_updating_{};
    ///< Last scheduled library build per protocol.
    std::map<std::string, tpp::future<void>> compilation_jobs_;

    /// The version of each library's latest build, bumped when a build is scheduled and when its sources change
    /// while it runs: a finished build reloads only while its version is still the latest. Main thread only.
    std::map<std::string, uint64_t> build_versions_;

    /// Since when a scheduled build of each protocol has waited for its script files. Main thread only.
    std::map<std::string, std::chrono::steady_clock::time_point> source_waits_;

    /// Protocols whose successful build has been announced (on_script_recompile) and whose
    /// library has not been loaded since.
    std::set<std::string> reloads_pending_;

    bool has_compilation_errors_{};

    delta_t elapsed_time_{};
};
} // namespace unravel
