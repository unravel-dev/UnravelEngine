#pragma once

#include <engine/scripting/ecs/systems/script_system.h>

#include <context/context.hpp>
#include <entt/entity/handle.hpp>

#include <string>
#include <vector>

namespace unravel
{

/**
 * @brief The editor commands scripts declare ([ContextMenu] methods, the methods [ContextMenuItem] items of script
 * members name, and [MenuItem] methods) and the one function that runs them, for the menu bar, the Inspector and the
 * MCP tools.
 *
 * The list is the script system's, listed again after every load of the script libraries (play start, play end, a
 * recompile). In edit mode a run is recorded with record_scene_changes and becomes one undo step named after the
 * command; in play it changes the running game, which play end puts back.
 */
namespace script_commands
{

using command = script_system::script_command;

/// The scene commands and editor windows run in: the game while playing, else the scene being edited (the open
/// prefab's in prefab mode).
auto get_scene(rtti::context& ctx) -> scene*;

/// The commands of the loaded script libraries; empty while scripting is not loaded. Main thread.
auto get_commands(rtti::context& ctx) -> const std::vector<command>&;

/// The command whose id ("Type.Method") or menu item path is @p name, or null.
auto find_command(rtti::context& ctx, const std::string& name) -> const command*;

/// The context menu commands of the script type @p type, in the order the library declares them: the commands of its
/// settings menu, without the items of its members' rows.
auto find_context_menus(rtti::context& ctx, const dotnet::type& type) -> std::vector<const command*>;

/// The [ContextMenuItem] commands the row of @p member of the script type @p type lists in its menu.
auto find_field_menus(rtti::context& ctx, const dotnet::type& type, const std::string& member)
    -> std::vector<const command*>;

/// The entities of @p entities that carry a script of @p cmd's type: what a context menu command runs on.
auto find_context_menu_targets(const command& cmd, const std::vector<entt::handle>& entities)
    -> std::vector<entt::handle>;

/// Why no command can run now, one sentence; empty when commands can run.
auto get_refusal(rtti::context& ctx) -> std::string;

/// What a menu item or button of @p cmd says when hovered: @p refusal when the command cannot run now, else its
/// documentation, else what it runs on.
auto get_tooltip(const command& cmd, const std::string& refusal) -> std::string;

/// What a run did.
struct run_result
{
    /// False when nothing ran: error says why.
    bool is_run{};
    /// Each call's return value as JSON: one per script for a context menu command, one for a menu item.
    std::vector<std::string> results;
    /// Why the run was refused or failed, one sentence; empty when it did not.
    std::string error;
    /// The script file and line an exception came from, when the error names them.
    std::string error_file;
    int error_line{};
    /// The run changed the running game: it made no undo step, and play end puts the game back.
    bool is_temporary{};
    /// In edit mode, whether the run changed the scene and made an undo step.
    bool made_undo_step{};
    /// What the undo step holds: entities the run made, destroyed and changed.
    size_t created{};
    size_t destroyed{};
    size_t changed{};
    /// With the whole-scene check, the changes the record could not put back, one sentence each.
    std::vector<std::string> missed;
};

/**
 * @brief Runs @p cmd in the scene being edited (the open prefab's in prefab mode) or, in play, in the game.
 *
 * A context menu command runs on each script of its type on @p targets, in their order; @p targets without one are
 * skipped, and a run with none is refused. A menu item runs once, with @p targets as its selection when it takes one.
 * The first exception stops the run: what ran before it stays, and in edit mode it is still the undo step.
 * @param check_whole_scene A developer check: saves every entity before and after the run and lists in missed what
 *        the undo step could not put back. Its cost follows the size of the scene.
 */
auto run(rtti::context& ctx, const command& cmd, const std::vector<entt::handle>& targets, bool check_whole_scene = false)
    -> run_result;

/**
 * @brief Runs the command named @p command_id at the editor's next action pass, outside the panel that asked: menus
 * and Inspector rows call this, so a command that destroys what the panel draws runs after the panel is done. An
 * error shows as a notification.
 */
void queue_run(rtti::context& ctx, const std::string& command_id, const std::vector<entt::handle>& targets);

} // namespace script_commands
} // namespace unravel
