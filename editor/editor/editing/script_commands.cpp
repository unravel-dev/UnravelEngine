#include "script_commands.h"

#include <editor/editing/actions/lambda_actions.h>
#include <editor/editing/actions/scene_changes_action.h>
#include <editor/editing/editing_manager.h>
#include <editor/imgui/integration/imgui_notify.h>
#include <editor/scripting/editor_script_system.h>
#include <engine/ecs/ecs.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/play_mode.h>
#include <engine/scripting/ecs/components/script_component.h>

#include <logging/logging.h>

#include <algorithm>

namespace unravel::script_commands
{
namespace
{

/// How long the notification of a failed command stays, in milliseconds.
constexpr int SCRIPT_COMMAND_ERROR_TOAST_MS = 6000;

/// One call of a context menu command: a script of its type and the entity carrying it.
struct script_command_call
{
    entt::handle entity;
    dotnet::object script;
};

/// The scripts of @p cmd's type on @p targets, in the targets' order and each entity's script order.
auto find_script_command_calls(const command& cmd, const std::vector<entt::handle>& targets)
    -> std::vector<script_command_call>
{
    std::vector<script_command_call> calls;
    for(const auto& target : targets)
    {
        const auto* comp = target ? target.try_get<script_component>() : nullptr;
        if(comp == nullptr)
        {
            continue;
        }
        for(const auto& script : comp->get_script_components())
        {
            if(!script.pinned || script.is_marked_for_destroy())
            {
                continue;
            }
            auto obj = script.pinned->get_object();
            if(obj.valid() && obj.get_type().equals(cmd.type))
            {
                calls.push_back({target, obj});
            }
        }
    }
    return calls;
}

/// The entities the calls run on, each once, in order.
auto get_script_command_entities(const std::vector<script_command_call>& calls) -> std::vector<entt::handle>
{
    std::vector<entt::handle> entities;
    for(const auto& call : calls)
    {
        if(std::find(entities.begin(), entities.end(), call.entity) == entities.end())
        {
            entities.push_back(call.entity);
        }
    }
    return entities;
}

/// The entities of @p targets that belong to @p scn.
auto get_script_command_scene_targets(const scene& scn, const std::vector<entt::handle>& targets)
    -> std::vector<entt::handle>
{
    std::vector<entt::handle> inside;
    for(const auto& target : targets)
    {
        if(target.valid() && target.registry() == scn.registry.get())
        {
            inside.push_back(target);
        }
    }
    return inside;
}

/// Adds what one call returned to @p result; false when it failed, which stops the run.
auto take_script_command_run(const script_system::script_command_run& call, run_result& result) -> bool
{
    if(!call.error.empty())
    {
        result.error = call.error;
        result.error_file = call.error_file;
        result.error_line = call.error_line;
        return false;
    }
    result.results.push_back(call.result);
    return true;
}

/// The scene commands run in: the game while playing, else the scene being edited.
auto get_script_command_scene(rtti::context& ctx, bool is_playing) -> scene*
{
    if(is_playing)
    {
        return &ctx.get_cached<ecs>().get_scene();
    }
    return ctx.get_cached<editing_manager>().get_active_scene(ctx);
}

} // namespace

auto get_commands(rtti::context& ctx) -> const std::vector<command>&
{
    static const std::vector<command> none;
    if(!ctx.has<script_system>())
    {
        return none;
    }
    return ctx.get_cached<script_system>().get_script_commands().commands;
}

auto find_command(rtti::context& ctx, const std::string& name) -> const command*
{
    const auto& commands = get_commands(ctx);
    const auto found = std::find_if(commands.begin(),
                                    commands.end(),
                                    [&](const command& cmd)
                                    {
                                        return cmd.id == name ||
                                               (cmd.kind == script_system::script_command_kind::menu_item &&
                                                cmd.path == name);
                                    });
    return found != commands.end() ? &*found : nullptr;
}

auto find_context_menus(rtti::context& ctx, const dotnet::type& type) -> std::vector<const command*>
{
    std::vector<const command*> found;
    if(!type.valid())
    {
        return found;
    }
    for(const auto& cmd : get_commands(ctx))
    {
        if(cmd.kind == script_system::script_command_kind::context_menu && cmd.member.empty() && cmd.type.equals(type))
        {
            found.push_back(&cmd);
        }
    }
    return found;
}

auto find_field_menus(rtti::context& ctx, const dotnet::type& type, const std::string& member)
    -> std::vector<const command*>
{
    std::vector<const command*> found;
    if(!type.valid() || member.empty())
    {
        return found;
    }
    for(const auto& cmd : get_commands(ctx))
    {
        if(cmd.kind == script_system::script_command_kind::context_menu && cmd.member == member &&
           cmd.type.equals(type))
        {
            found.push_back(&cmd);
        }
    }
    return found;
}

auto find_context_menu_targets(const command& cmd, const std::vector<entt::handle>& entities)
    -> std::vector<entt::handle>
{
    return get_script_command_entities(find_script_command_calls(cmd, entities));
}

auto get_tooltip(const command& cmd, const std::string& refusal) -> std::string
{
    if(!refusal.empty())
    {
        return refusal;
    }
    if(!cmd.summary.empty())
    {
        return cmd.summary;
    }
    return fmt::format("Runs {} on each selected entity that carries the script.", cmd.id);
}

auto get_refusal(rtti::context& ctx) -> std::string
{
    if(!ctx.has<script_system>() || !ctx.has<editing_manager>())
    {
        return "Scripting is not available in this editor.";
    }
    auto& scripts = ctx.get_cached<script_system>();
    if(!scripts.is_scripting_loaded())
    {
        return "The scripts are not loaded, so their commands cannot run.";
    }
    if(scripts.is_build_pending("app") || scripts.is_build_pending("engine") ||
       editor_script_system::is_build_pending(scripts))
    {
        return "The scripts are being built: their commands run once the new build is loaded.";
    }
    if(ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_splash())
    {
        return "Play is starting: commands run once the game runs or after play stops.";
    }
    return {};
}

auto run(rtti::context& ctx, const command& cmd, const std::vector<entt::handle>& targets, bool check_whole_scene)
    -> run_result
{
    run_result result;
    result.error = get_refusal(ctx);
    if(!result.error.empty())
    {
        return result;
    }
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    auto* scn = get_script_command_scene(ctx, is_playing);
    if(scn == nullptr || !scn->registry)
    {
        result.error = "No scene is open for the command to run in.";
        return result;
    }
    const auto scene_targets = get_script_command_scene_targets(*scn, targets);
    const bool is_context_menu = cmd.kind == script_system::script_command_kind::context_menu;
    const auto calls = is_context_menu ? find_script_command_calls(cmd, scene_targets) : std::vector<script_command_call>{};
    if(is_context_menu && calls.empty())
    {
        result.error = fmt::format("None of the entities carries {}, the script the command runs on.", cmd.type_name);
        return result;
    }

    auto& scripts = ctx.get_cached<script_system>();
    const auto run_calls = [&]()
    {
        if(!is_context_menu)
        {
            std::vector<entt::entity> selection;
            if(cmd.takes_selection)
            {
                for(const auto& target : scene_targets)
                {
                    selection.push_back(target.entity());
                }
            }
            take_script_command_run(
                scripts.run_script_command(cmd, *scn, {}, hpp::span<const entt::entity>(selection.data(), selection.size())),
                result);
            return;
        }
        for(const auto& call : calls)
        {
            // An earlier call can destroy an entity of a later one.
            if(call.entity.valid() &&
               !take_script_command_run(scripts.run_script_command(cmd, *scn, call.script, {}), result))
            {
                return;
            }
        }
    };

    if(is_playing)
    {
        // The running game changes as it would from its own code; play end puts it back.
        result.is_run = true;
        result.is_temporary = true;
        run_calls();
        return result;
    }

    auto& em = ctx.get_cached<editing_manager>();
    const auto saved = is_context_menu ? get_script_command_entities(calls) : scene_targets;
    auto record = record_scene_changes(*scn, cmd.label, saved, run_calls, check_whole_scene);
    if(!record.is_recorded)
    {
        result.error = "Another command is being recorded, so this one did not run.";
        return result;
    }
    result.is_run = true;
    result.missed = std::move(record.missed);
    for(const auto& missed : result.missed)
    {
        APPLOG_WARNING("{} changed what its undo step cannot put back: {}", cmd.id, missed);
    }
    if(record.action)
    {
        result.created = record.action->changes.count_created();
        result.destroyed = record.action->changes.count_destroyed();
        result.changed = record.action->changes.count_changed();
        // Undo steps also when the caller opened no undo scope (a menu, a queued run).
        const editing_manager::undo_scope scope(&em);
        em.do_action(cmd.label, record.action);
        result.made_undo_step = true;
    }
    return result;
}

void queue_run(rtti::context& ctx, const std::string& command_id, const std::vector<entt::handle>& targets)
{
    auto& em = ctx.get_cached<editing_manager>();
    em.queue_action<untracked_editor_state_action_t>(
        command_id,
        [command_id, targets]()
        {
            auto& ctx = engine::context();
            const auto* cmd = find_command(ctx, command_id);
            const auto result = cmd != nullptr ? run(ctx, *cmd, targets)
                                               : run_result{.error = fmt::format("The scripts no longer have the "
                                                                                 "command {}.",
                                                                                 command_id)};
            if(!result.error.empty())
            {
                ImGui::PushNotification(
                    ImGuiToast(ImGuiToastType_Error, SCRIPT_COMMAND_ERROR_TOAST_MS, "%s", result.error.c_str()));
            }
        });
}

} // namespace unravel::script_commands
