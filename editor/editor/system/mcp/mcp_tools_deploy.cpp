#include "mcp_asset_lookup.h"
#include "mcp_meta_properties.h"
#include "mcp_profile_utils.h"
#include "mcp_project_paths.h"
#include "mcp_tools_common.h"

#include <deploy/content.h>
#include <deploy/deploy_settings.h>
#include <deploy/keys.h>
#include <editor/deploy/deploy_android.h>
#include <editor/deploy/deploy_pipeline.h>
#include <editor/deploy/deploy_preflight.h>
#include <editor/deploy/deploy_steam.h>
#include <editor/deploy/project_releases.h>
#include <editor/deploy/web_public_link.h>
#include <engine/assets/asset_manager.h>
#include <editor/hub/hub.h>
#include <editor/hub/panels/deploy_panel/deploy_panel.h>
#include <editor/hub/panels/panel.h>
#include <editor/system/mcp_manager.h>
#include <editor/system/project_manager.h>
#include <filesystem/filesystem.h>

#include <chrono>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace unravel::mcp
{
namespace
{

constexpr int64_t k_default_deploy_timeout_ms = 180000;
constexpr int64_t k_max_deploy_timeout_ms = 900000;
constexpr auto k_deploy_poll_interval = std::chrono::milliseconds(250);
/// cloudflared connects its tunnel within seconds; longer means the network blocks it.
constexpr int64_t k_default_share_timeout_ms = 30000;
constexpr int64_t k_max_share_timeout_ms = 120000;
constexpr const char* k_share_action = "share";
constexpr const char* k_stop_action = "stop";
constexpr const char* k_status_action = "status";

/// The Deploy window owns the editor's deploy state - the toolbar's Deploy and Run shows the same
/// progress - so a deploy started here is the one the user sees, and two cannot overlap.
auto get_deploy_panel(rtti::context& ctx) -> deploy_panel*
{
    if(!ctx.has<hub>())
    {
        return nullptr;
    }
    return &ctx.get_cached<hub>().get_panels().get_deploy_panel();
}

/// One step's state; a failed step is ready and has an error.
struct step_status
{
    std::string name;
    bool ready{false};
    std::string error;
};

/// Reads the panel's jobs. Main thread only: the panel replaces and clears its map there.
auto collect_step_status(rtti::context& ctx, std::vector<step_status>& out) -> size_t
{
    auto* panel = get_deploy_panel(ctx);
    if(panel == nullptr)
    {
        return 0;
    }
    size_t ready = 0;
    for(const auto& step : panel->get_jobs())
    {
        step_status status;
        status.name = step.name;
        status.ready = step.job.is_ready();
        status.error = deployment::get_step_error(step.job);
        ready += status.ready ? 1 : 0;
        out.push_back(std::move(status));
    }
    return ready;
}

auto steps_to_json(const std::vector<step_status>& steps) -> std::string
{
    std::string json = "[";
    bool first = true;
    for(const auto& step : steps)
    {
        if(!first)
        {
            json += ",";
        }
        first = false;
        json += fmt::format(R"({{"step":{},"done":{},"error":{}}})",
                            make_json_string(step.name),
                            bool_to_json(step.ready),
                            step.error.empty() ? "null" : make_json_string(step.error));
    }
    json += "]";
    return json;
}

struct deploy_snapshot
{
    std::vector<step_status> steps;
    size_t ready{0};
    std::string location;
};

auto take_snapshot(rtti::context& ctx) -> deploy_snapshot
{
    deploy_snapshot snapshot;
    snapshot.ready = collect_step_status(ctx, snapshot.steps);
    // The folder of the work the window tracks (an upload or a run may be another profile's), as the window shows it;
    // with nothing tracked, the deploy profile's.
    const auto* panel = get_deploy_panel(ctx);
    if(panel != nullptr && !snapshot.steps.empty() && !panel->get_deployed_location().empty())
    {
        snapshot.location = fs::to_utf8_string(panel->get_deployed_location());
    }
    else if(ctx.has<project_manager>())
    {
        snapshot.location = fs::to_utf8_string(get_output_location(ctx.get_cached<project_manager>().get_deploy_request()));
    }
    return snapshot;
}

/// The progress of the current or last deploy the Deploy window tracks.
auto deploy_progress_json(const deploy_snapshot& snapshot) -> std::string
{
    if(snapshot.steps.empty())
    {
        return R"({"deploying":false,"steps":[],"note":"No deploy was started in this editor session."})";
    }
    return fmt::format(R"({{"deploying":{},"done":{},"total":{},"location":{},"steps":{}}})",
                       bool_to_json(snapshot.ready < snapshot.steps.size()),
                       snapshot.ready,
                       snapshot.steps.size(),
                       make_json_string(snapshot.location),
                       steps_to_json(snapshot.steps));
}

/// Waits for the jobs the Deploy window shows to end, or for the deadline. It waits on the HTTP worker so frames
/// keep pumping; each look at the jobs hops to the main thread, where the panel owns them.
auto wait_for_panel_jobs(rtti::context& ctx, mcp_manager& mcp, std::chrono::steady_clock::time_point deadline) -> deploy_snapshot
{
    deploy_snapshot snapshot;
    while(true)
    {
        auto taken = mcp.invoke_on_main(
            [&ctx]() -> deploy_snapshot
            {
                return take_snapshot(ctx);
            });
        if(taken)
        {
            snapshot = std::move(*taken);
        }
        const bool finished = !snapshot.steps.empty() && snapshot.ready == snapshot.steps.size();
        const bool is_untracked = taken && snapshot.steps.empty();
        if(finished || is_untracked || std::chrono::steady_clock::now() >= deadline ||
           !mcp.sleep_unless_stopping(k_deploy_poll_interval))
        {
            return snapshot;
        }
    }
}

/// What the jobs wait_for_panel_jobs waited for came to: done, failed with the failed steps, or still running.
auto make_jobs_result(const deploy_snapshot& snapshot) -> tool_result
{
    if(snapshot.steps.empty())
    {
        return {.text = "The deploy's steps are no longer tracked; check the deploy folder and logs_get_recent", .is_error = true};
    }
    if(snapshot.ready < snapshot.steps.size())
    {
        return {.text = fmt::format(R"({{"ok":false,"timed_out":true,"done":{},"total":{},"location":{},)"
                                    R"("steps":{},"note":"The deploy is still running; poll deploy_get_state."}})",
                                    snapshot.ready,
                                    snapshot.steps.size(),
                                    make_json_string(snapshot.location),
                                    steps_to_json(snapshot.steps)),
                .is_error = true};
    }
    std::vector<std::string> failed;
    for(const auto& step : snapshot.steps)
    {
        if(!step.error.empty())
        {
            failed.push_back(step.name + ": " + step.error);
        }
    }
    if(!failed.empty())
    {
        return {.text = fmt::format(R"({{"ok":false,"location":{},"failed_steps":{},"steps":{}}})",
                                    make_json_string(snapshot.location),
                                    strings_to_json_array(failed),
                                    steps_to_json(snapshot.steps)),
                .is_error = true};
    }
    return {.text = fmt::format(R"({{"ok":true,"location":{},"steps":{}}})",
                                make_json_string(snapshot.location),
                                steps_to_json(snapshot.steps)),
            .is_error = false};
}

/// The arguments of a web profile's own settings.
constexpr const char* WEB_SETTING_KEYS[] = {"web_graphics",
                                            "web_fallback_notice",
                                            "web_help_link",
                                            "web_run_graphics",
                                            "web_texture_compression",
                                            "web_phone_texture_compression",
                                            "web_lowers_settings_on_phones"};

/// The name deploy_settings.cpp reflects for @p value, as a JSON string; null for a value it does not declare.
template<typename Enum>
auto deploy_enum_name_json(Enum value) -> std::string
{
    for(auto [id, data] : entt::resolve<Enum>().data())
    {
        if(data.get({}).template cast<Enum>() == value)
        {
            return make_json_string(std::string(entt::get_name(data)));
        }
    }
    return "null";
}

/// The reflected names of @p Enum as a JSON array, for a schema's "enum".
template<typename Enum>
auto enum_names_json() -> std::string
{
    return strings_to_json_array(meta_enum_names(entt::resolve<Enum>()));
}

/// Sets `out` from the reflected name at `key` when the arguments have one; false (with `error`) for an unknown name.
template<typename Enum>
auto read_enum_name(const simdjson::dom::object& args, const char* key, Enum& out, std::string& error) -> bool
{
    std::string name;
    if(!read_string(args, key, name))
    {
        return true;
    }
    entt::meta_any value;
    if(!find_meta_enum_value(entt::resolve<Enum>(), name, value, error))
    {
        error = std::string(key) + ": " + error;
        return false;
    }
    out = value.cast<Enum>();
    return true;
}

auto android_permissions_to_json(const android_permissions& permissions) -> std::string
{
    std::string json = "{";
    for(const auto& entry : deployment::get_android_permission_entries())
    {
        json += fmt::format(R"("{}":{},)", entry.key, bool_to_json(permissions.*entry.member));
    }
    return json + R"("other":)" + strings_to_json_array(permissions.other) + "}";
}

auto android_settings_to_json(const android_deploy_settings& android, const std::string& device) -> std::string
{
    return fmt::format(
        R"({{"application_id":{},"permissions":{},"version_code":{},"orientation":{},"texture_compression":{},"icon":{},"icon_background":{},"release":{},"keystore":{},"key_alias":{},"additions":{},"device":{}}})",
        android.application_id.empty() ? "null" : make_json_string(android.application_id),
        android_permissions_to_json(android.permissions),
        android.version_code,
        deploy_enum_name_json(android.screen_orientation),
        deploy_enum_name_json(android.texture_compression),
        asset_handle_key_json(android.icon),
        color_to_json(android.icon_background),
        bool_to_json(android.release),
        android.keystore.empty() ? "null" : make_json_string(fs::to_utf8_string(android.keystore)),
        android.key_alias.empty() ? "null" : make_json_string(android.key_alias),
        android.additions.empty() ? "null" : make_json_string(fs::to_utf8_string(android.additions)),
        device.empty() ? "null" : make_json_string(device));
}

/// The Android side of deploy_get_state: the editor's player, this machine's tools, the devices from the
/// last listing (which this call starts again) and whether a game runs on one.
auto android_state_to_json(rtti::context& ctx, const deploy_settings& params) -> std::string
{
    deployment::refresh_android_devices(ctx);
    const auto& player = deployment::get_android_template();
    const auto tools = deployment::get_android_toolchain();
    std::string devices = "[";
    for(const auto& device : deployment::get_android_devices())
    {
        devices += fmt::format(R"({}{{"serial":{},"name":{},"model":{},"android_version":{},"state":{},"aliases":{}}})",
                               devices.size() > 1 ? "," : "",
                               make_json_string(device.serial),
                               make_json_string(device.device_name),
                               make_json_string(device.model),
                               make_json_string(device.android_version),
                               make_json_string(device.state),
                               strings_to_json_array(device.aliases));
    }
    devices += "]";
    const auto conflict = deployment::get_android_install_conflict();
    return fmt::format(
        R"({{"player":{{"found":{},"error":{}}},"tools":{{"sdk":{},"java":{},"error":{}}},"application_id":{},"devices":{},"game_running":{},"install_conflict":{}}})",
        bool_to_json(player.is_found()),
        player.error.empty() ? "null" : make_json_string(player.error),
        tools.sdk.empty() ? "null" : make_json_string(fs::to_utf8_string(tools.sdk)),
        tools.java.empty() ? "null" : make_json_string(fs::to_utf8_string(tools.java)),
        tools.error.empty() ? "null" : make_json_string(tools.error),
        make_json_string(deployment::get_android_application_id(ctx, params)),
        devices,
        bool_to_json(deployment::is_android_game_running()),
        conflict.empty() ? "null" : make_json_string(conflict));
}

/// Reads android_icon, a texture's key or uid; null or an empty string choose the engine's logo.
auto read_android_icon(rtti::context& ctx, const simdjson::dom::object& args, android_deploy_settings& android, std::string& error) -> bool
{
    simdjson::dom::element value;
    if(args["android_icon"].get(value) != simdjson::SUCCESS)
    {
        return true;
    }
    std::string key;
    if(!value.is_null() && !parse_string(value, key, error))
    {
        return false;
    }
    if(key.empty())
    {
        android.icon = {};
        return true;
    }
    auto icon = find_existing_asset<gfx::texture>(ctx, to_asset_key(key), error);
    if(!icon)
    {
        return false;
    }
    android.icon = icon;
    return true;
}

/// Reads desktop_icon, a texture's key or uid; null or an empty string choose the engine's logo. `is_given` says
/// whether the arguments had it.
auto read_desktop_icon(rtti::context& ctx,
                       const simdjson::dom::object& args,
                       desktop_deploy_settings& desktop,
                       bool& is_given,
                       std::string& error) -> bool
{
    simdjson::dom::element value;
    is_given = args["desktop_icon"].get(value) == simdjson::SUCCESS;
    if(!is_given)
    {
        return true;
    }
    std::string key;
    if(!value.is_null() && !parse_string(value, key, error))
    {
        return false;
    }
    if(key.empty())
    {
        desktop.icon = {};
        return true;
    }
    auto icon = find_existing_asset<gfx::texture>(ctx, to_asset_key(key), error);
    if(!icon)
    {
        return false;
    }
    desktop.icon = icon;
    return true;
}

/// Reads a Steam id at `key` when the arguments have one: a whole number from 0 (none) up. Any other value is
/// refused, not skipped.
auto read_steam_id(const simdjson::dom::object& args, const char* key, std::uint32_t& id, std::string& error) -> bool
{
    simdjson::dom::element value;
    if(args[key].get(value) != simdjson::SUCCESS)
    {
        return true;
    }
    int64_t number = 0;
    if(value.get(number) != simdjson::SUCCESS || number < 0 || number > std::numeric_limits<std::uint32_t>::max())
    {
        error = fmt::format("{} must be a whole number from 0 to {}.", key, std::numeric_limits<std::uint32_t>::max());
        return false;
    }
    id = static_cast<std::uint32_t>(number);
    return true;
}

/// Reads a Steam name at `key` when the arguments have one: text, or null for none. Any other value is refused.
auto read_steam_name(const simdjson::dom::object& args, const char* key, std::string& name, std::string& error) -> bool
{
    simdjson::dom::element value;
    if(args[key].get(value) != simdjson::SUCCESS || parse_string(value, name, error))
    {
        return true;
    }
    error = fmt::format("{} must be text or null.", key);
    return false;
}

/// The desktop settings deploy_set_settings takes, read over the profile's: desktop_icon and steam_*. `is_given`
/// says whether the arguments had any.
/// desktop_graphics: the graphics APIs a desktop build ships, as booleans by name. A partial object changes only
/// what it names; `is_given` says whether the arguments had one.
auto read_desktop_graphics(const simdjson::dom::object& args, desktop_graphics_apis& graphics, bool& is_given, std::string& error)
    -> bool
{
    simdjson::dom::element value;
    is_given = args["desktop_graphics"].get(value) == simdjson::SUCCESS;
    if(!is_given)
    {
        return true;
    }
    simdjson::dom::object chosen;
    if(value.get(chosen) != simdjson::SUCCESS)
    {
        error = "desktop_graphics is an object of booleans: direct3d12, direct3d11, metal, vulkan, opengl.";
        return false;
    }
    read_bool(chosen, "direct3d12", graphics.direct3d12);
    read_bool(chosen, "direct3d11", graphics.direct3d11);
    read_bool(chosen, "metal", graphics.metal);
    read_bool(chosen, "vulkan", graphics.vulkan);
    read_bool(chosen, "opengl", graphics.opengl);
    return true;
}

auto read_desktop_settings(rtti::context& ctx,
                           const simdjson::dom::object& args,
                           desktop_deploy_settings& desktop,
                           bool& is_given,
                           std::string& error) -> bool
{
    static constexpr const char* STEAM_KEYS[] = {"steam_app_id", "steam_depot_id", "steam_account", "steam_branch"};
    const bool has_steam = std::any_of(std::begin(STEAM_KEYS),
                                       std::end(STEAM_KEYS),
                                       [&args](const char* key)
                                       {
                                           simdjson::dom::element value;
                                           return args[key].get(value) == simdjson::SUCCESS;
                                       });
    bool has_icon = false;
    bool has_graphics = false;
    if(!read_desktop_graphics(args, desktop.graphics, has_graphics, error) ||
       !read_desktop_icon(ctx, args, desktop, has_icon, error) ||
       !read_steam_id(args, "steam_app_id", desktop.steam.app_id, error) ||
       !read_steam_id(args, "steam_depot_id", desktop.steam.depot_id, error) ||
       !read_steam_name(args, "steam_account", desktop.steam.account, error) ||
       !read_steam_name(args, "steam_branch", desktop.steam.branch, error))
    {
        return false;
    }
    is_given = has_icon || has_steam || has_graphics;
    return true;
}

/// Reads the web profile's settings (WEB_SETTING_KEYS); `is_given` says whether the arguments had any.
auto read_web_settings(const simdjson::dom::object& args, web_deploy_settings& web, bool& is_given, std::string& error) -> bool
{
    is_given = std::any_of(std::begin(WEB_SETTING_KEYS),
                           std::end(WEB_SETTING_KEYS),
                           [&args](const char* key)
                           {
                               simdjson::dom::element value;
                               return args[key].get(value) == simdjson::SUCCESS;
                           });
    read_string(args, "web_help_link", web.help_link);
    read_bool(args, "web_lowers_settings_on_phones", web.lowers_settings_on_phones);
    return read_enum_name(args, "web_graphics", web.graphics, error) &&
           read_enum_name(args, "web_fallback_notice", web.fallback_notice, error) &&
           read_enum_name(args, "web_run_graphics", web.run_graphics, error) &&
           read_enum_name(args, "web_texture_compression", web.texture_compression, error) &&
           read_enum_name(args, "web_phone_texture_compression", web.phone_texture_compression, error);
}

auto web_settings_to_json(const web_deploy_settings& web) -> std::string
{
    return fmt::format(
        R"({{"graphics":{},"fallback_notice":{},"help_link":{},"run_graphics":{},"texture_compression":{},"phone_texture_compression":{},)"
        R"("lowers_settings_on_phones":{}}})",
        deploy_enum_name_json(web.graphics),
        deploy_enum_name_json(web.fallback_notice),
        make_json_string(web.help_link),
        deploy_enum_name_json(web.run_graphics),
        deploy_enum_name_json(web.texture_compression),
        deploy_enum_name_json(web.phone_texture_compression),
        web.lowers_settings_on_phones ? "true" : "false");
}

auto desktop_settings_to_json(const desktop_deploy_settings& desktop) -> std::string
{
    const auto& steam = desktop.steam;
    const auto& graphics = desktop.graphics;
    return fmt::format(R"({{"icon":{},"graphics":{{"direct3d12":{},"direct3d11":{},"metal":{},"vulkan":{},"opengl":{}}},"steam":{{"app_id":{},"depot_id":{},"account":{},"branch":{}}}}})",
                       asset_handle_key_json(desktop.icon),
                       bool_to_json(graphics.direct3d12),
                       bool_to_json(graphics.direct3d11),
                       bool_to_json(graphics.metal),
                       bool_to_json(graphics.vulkan),
                       bool_to_json(graphics.opengl),
                       steam.app_id,
                       steam.depot_id,
                       steam.account.empty() ? "null" : make_json_string(steam.account),
                       steam.branch.empty() ? "null" : make_json_string(steam.branch));
}

/// android_permissions: the named permissions as booleans and `other` as names. A partial object changes
/// only what it names.
auto read_android_permissions(const simdjson::dom::object& args, android_permissions& permissions, std::string& error) -> bool
{
    simdjson::dom::element value;
    if(args["android_permissions"].get(value) != simdjson::SUCCESS)
    {
        return true;
    }
    simdjson::dom::object object;
    if(value.get(object) != simdjson::SUCCESS)
    {
        error = "android_permissions must be an object";
        return false;
    }
    for(const auto& entry : deployment::get_android_permission_entries())
    {
        read_bool(object, entry.key, permissions.*entry.member);
    }
    simdjson::dom::element other;
    if(object["other"].get(other) != simdjson::SUCCESS)
    {
        return true;
    }
    // The list given replaces the profile's.
    std::vector<std::string> names;
    if(!parse_string_array(other, names, error, "other"))
    {
        return false;
    }
    permissions.other = std::move(names);
    return true;
}

/// The Android settings deploy_set_settings takes, read over the profile's; `is_given` says whether the
/// arguments had any.
auto read_android_settings(rtti::context& ctx, const simdjson::dom::object& args, android_deploy_settings& android, bool& is_given, std::string& error)
    -> bool
{
    static constexpr const char* ANDROID_KEYS[] = {"android_application_id",
                                                   "android_permissions",
                                                   "android_version_code",
                                                   "android_orientation",
                                                   "android_texture_compression",
                                                   "android_icon",
                                                   "android_icon_background",
                                                   "android_release",
                                                   "android_keystore",
                                                   "android_key_alias",
                                                   "android_additions"};
    is_given = std::any_of(std::begin(ANDROID_KEYS),
                           std::end(ANDROID_KEYS),
                           [&args](const char* key)
                           {
                               simdjson::dom::element value;
                               return args[key].get(value) == simdjson::SUCCESS;
                           });
    if(!read_enum_name(args, "android_orientation", android.screen_orientation, error) ||
       !read_enum_name(args, "android_texture_compression", android.texture_compression, error) ||
       !read_android_icon(ctx, args, android, error) || !read_android_permissions(args, android.permissions, error))
    {
        return false;
    }
    simdjson::dom::element background;
    if(args["android_icon_background"].get(background) == simdjson::SUCCESS && !parse_color(background, android.icon_background, error))
    {
        return false;
    }
    read_string(args, "android_application_id", android.application_id);
    const auto version_code = read_int64_or(args, "android_version_code", android.version_code);
    android.version_code = static_cast<std::uint32_t>(std::max<int64_t>(1, version_code));
    read_bool(args, "android_release", android.release);
    std::string keystore;
    if(read_string(args, "android_keystore", keystore))
    {
        android.keystore = fs::from_utf8_string(keystore);
    }
    read_string(args, "android_key_alias", android.key_alias);
    std::string additions;
    if(read_string(args, "android_additions", additions))
    {
        android.additions = fs::from_utf8_string(additions);
    }
    return true;
}

/// The profile the arguments name at `key`, checked, or the deploy profile when they name none.
auto read_target_profile(const project_manager& pm,
                         const simdjson::dom::object& args,
                         const char* key,
                         std::string& profile,
                         std::string& error) -> bool
{
    profile = pm.get_deploy_profile();
    return read_profile_argument(pm, args, key, profile, error);
}

/// The deploy settings a deploy_set_settings call names, besides location and patch_release, as the tool names
/// them: they go where its scope says.
auto get_scoped_settings_given(const simdjson::dom::object& args) -> std::vector<std::string>
{
    std::vector<std::string> given;
    for(const auto& name : get_deploy_argument_names())
    {
        simdjson::dom::element value;
        if(name != "location" && name != "patch_release" && args[name].get(value) == simdjson::SUCCESS)
        {
            given.push_back(name);
        }
    }
    return given;
}

/// A deploy override to drop: the setting's name as the tool takes it, and its stored path.
struct deploy_revert
{
    std::string name;
    std::string path;
};

/// Reads the revert argument: deploy settings, named as the tool's arguments, a profile stops overriding.
auto read_revert_argument(const simdjson::dom::object& args, std::vector<deploy_revert>& reverts, std::string& error) -> bool
{
    std::vector<std::string> names;
    if(!read_string_array(args, "revert", names, error, false))
    {
        return false;
    }
    for(const auto& name : names)
    {
        const auto path = find_deploy_setting_path(name);
        if(path.empty())
        {
            error = fmt::format("{} is no deploy setting. deploy_get_state's settings name them.", name);
            return false;
        }
        if(!deployment::is_overridable_deploy_path(path))
        {
            error = fmt::format("{} is shared by every profile, so no profile overrides it.", name);
            return false;
        }
        reverts.push_back({name, path});
    }
    return true;
}

/// The profiles as the deploy tools list them: each with its platform.
auto profile_names_to_json(const project_manager& pm) -> std::string
{
    std::string json = "[";
    for(const auto& profile : pm.get_profiles().get_all())
    {
        json += fmt::format(R"({}{{"name":{},"platform":{}}})",
                            json.size() > 1 ? "," : "",
                            make_json_string(profile.name),
                            make_json_string(get_platform_name(profile.platform)));
    }
    return json + "]";
}

/// The platform argument is the profile's now: name what to do instead.
auto refuse_platform_argument(const simdjson::dom::object& args, std::string& error) -> bool
{
    simdjson::dom::element value;
    if(args["platform"].get(value) != simdjson::SUCCESS)
    {
        return true;
    }
    error = "platform is no deploy setting: it belongs to the profile. Pass profile (settings_profiles_list lists them, "
            "and settings_profiles_create makes an Android one).";
    return false;
}

auto deploy_settings_to_json(const deploy_settings& params) -> std::string
{
    return fmt::format(
        R"({{"profile":{},"platform":{},"location":{},"output":{},"deploy_dependencies":{},"run_after_deploy":{},"run_arguments":{},"extra_files":{},"post_command":{},"cook_assets":{},"include_debug_symbols":{},"trim_framework":{},"kept_assemblies":{},"pack_assets":{},"patch_release":{},"only_used_assets":{},"scenes":{},"include":{},"exclude":{},"android":{},"desktop":{},"web":{}}})",
        make_json_string(params.profile),
        make_json_string(get_platform_name(params.deploy_target)),
        params.deploy_location.empty() ? "null" : make_json_string(fs::to_utf8_string(params.deploy_location)),
        params.deploy_location.empty() ? "null" : make_json_string(fs::to_utf8_string(get_output_location(params))),
        bool_to_json(params.deploy_dependencies),
        bool_to_json(params.deploy_and_run),
        make_json_string(params.deploy_run_arguments),
        params.deploy_extra_files.empty() ? "null" : make_json_string(fs::to_utf8_string(params.deploy_extra_files)),
        params.deploy_post_command.empty() ? "null" : make_json_string(params.deploy_post_command),
        bool_to_json(params.deploy_cooked_assets),
        bool_to_json(params.deploy_debug_symbols),
        bool_to_json(params.deploy_trim_framework),
        make_json_string(params.deploy_kept_assemblies),
        bool_to_json(params.deploy_packed_assets),
        params.deploy_patch_release.empty() ? "null" : make_json_string(params.deploy_patch_release),
        bool_to_json(params.deploy_only_used_assets),
        strings_to_json_array(params.deploy_scenes),
        strings_to_json_array(params.deploy_included),
        strings_to_json_array(params.deploy_excluded),
        params.deploy_target == deploy_platform::android ? android_settings_to_json(params.android, params.android_device)
                                                         : std::string("null"),
        params.deploy_target == deploy_platform::desktop ? desktop_settings_to_json(params.desktop) : std::string("null"),
        params.deploy_target == deploy_platform::web ? web_settings_to_json(params.web) : std::string("null"));
}

/// The deploy settings a profile overrides, as deploy_set_settings names them.
auto deploy_overrides_to_json(const settings_profile& profile) -> std::string
{
    return strings_to_json_array(to_deploy_argument_names(profile.deploy.get_paths()));
}

/// Replaces `out` with the string array at `key` when the arguments have one.
auto read_key_list(const simdjson::dom::object& args, const char* key, std::vector<std::string>& out, std::string& error)
    -> bool
{
    simdjson::dom::element element;
    if(args[key].get(element))
    {
        return true;
    }
    std::vector<std::string> values;
    if(!parse_string_array(element, values, error, key))
    {
        return false;
    }
    out = std::move(values);
    return true;
}

/// Whether an entry passes deploy_get_content's folder and show arguments.
auto is_content_listed(const deploy_settings& params,
                       const deployment::content_entry& entry,
                       const std::string& folder,
                       deployment::content_filter filter) -> bool
{
    return (folder.empty() || deployment::is_key_under(entry.key, folder)) && deployment::passes_filter(params, entry, filter);
}

auto named_folders_to_json(const std::vector<deployment::named_folder>& folders) -> std::string
{
    std::string json = "[";
    for(const auto& folder : folders)
    {
        json += fmt::format(R"({}{{"folder":{},"scripts":{}}})",
                            json.size() > 1 ? "," : "",
                            make_json_string(folder.key),
                            strings_to_json_array(folder.scripts));
    }
    return json + "]";
}

auto content_entry_to_json(const deploy_settings& params, const deployment::content_entry& entry) -> std::string
{
    return fmt::format(R"({{"key":{},"ships":{},"reason":"{}","used":{},"used_by":{},"size":{}}})",
                       make_json_string(entry.key),
                       bool_to_json(deployment::is_shipped(params, entry)),
                       deployment::get_reason_name(deployment::get_reason(params, entry)),
                       bool_to_json(entry.is_used),
                       entry.used_by.empty() ? "null" : make_json_string(entry.used_by),
                       entry.size);
}

/// Sets the destination as the Deploy window stores it: relative to the project's folder when it lies
/// in the project. A missing folder outside the project is created when asked; one in the project is
/// left to the deploy, after the checks that keep it out of the folders the editor manages.
auto apply_location(fs::path& destination, const std::string& location, bool create_location, std::string& error) -> bool
{
    const auto project_root = deployment::get_project_root();
    const fs::path given = fs::from_utf8_string(location);
    const fs::path target = fs::resolve_relative_to(given, project_root);
    if(!target.is_absolute())
    {
        error = "location must be absolute or relative to the project folder: " + location;
        return false;
    }
    fs::error_code ec;
    if(create_location && !fs::exists(target, ec) && !deployment::is_inside_project(target))
    {
        fs::create_directories(target, ec);
        if(ec)
        {
            error = "Failed to create deploy location: " + location + " (" + ec.message() + ")";
            return false;
        }
    }
    destination = fs::make_relative_if_inside(target, project_root);
    return true;
}

/// Tidies the scene list and the rules as the Deploy window stores them, against what @p profile ships; the keys
/// that name nothing in the project come back as warnings.
auto normalize_deploy_keys(rtti::context& ctx, deploy_settings& params, const std::string& profile) -> std::vector<std::string>
{
    auto& pm = ctx.get_cached<project_manager>();
    const auto shipped_settings = pm.get_profile_settings(profile);
    const auto found = deployment::list_content(deployment::make_project_content_source(ctx.get_cached<asset_manager>(), shipped_settings));
    std::vector<std::string> warnings;
    for(const auto& key : deployment::normalize_keys(params, found))
    {
        warnings.push_back(key + " names no asset or folder of the project; it matches nothing");
    }
    return warnings;
}

/// What deploy_get_content walks from, taken on the main thread.
struct content_request
{
    deployment::content_source source;
    deploy_settings params;
    std::string startup_scene;
};

auto get_public_link_state_name(deployment::public_link_state state) -> const char*
{
    switch(state)
    {
        case deployment::public_link_state::starting:
            return "starting";
        case deployment::public_link_state::running:
            return "running";
        case deployment::public_link_state::failed:
            return "failed";
        case deployment::public_link_state::stopped:
            break;
    }
    return "stopped";
}

/// A JSON string, or null for an empty one.
auto make_json_string_or_null(const std::string& value) -> std::string
{
    return value.empty() ? std::string("null") : make_json_string(value);
}

auto public_link_to_json(const deployment::public_link_status& status) -> std::string
{
    return fmt::format(R"({{"state":{},"profile":{},"address":{},"error":{}}})",
                       make_json_string(get_public_link_state_name(status.state)),
                       make_json_string_or_null(status.profile),
                       make_json_string_or_null(status.page_address),
                       make_json_string_or_null(status.error));
}

/// deploy_share_web's action on the main thread: share the profile's deploy, stop sharing, or nothing for status.
auto run_public_link_action(rtti::context& ctx, const simdjson::dom::object& args, const std::string& action) -> tool_result
{
    if(action == k_stop_action)
    {
        deployment::stop_public_link();
        return {.text = "stopped", .is_error = false};
    }
    if(action != k_share_action)
    {
        return {.text = "status", .is_error = false};
    }
    std::string error;
    auto* pm = get_open_project(ctx, error);
    std::string profile;
    if(pm == nullptr || !read_target_profile(*pm, args, "profile", profile, error))
    {
        return {.text = error, .is_error = true};
    }
    error = deployment::start_public_link(ctx, *pm->get_profile_deploy_settings(profile));
    return {.text = error.empty() ? std::string("started") : error, .is_error = !error.empty()};
}

} // namespace

auto require_not_deploying(rtti::context& ctx, std::string& error) -> bool
{
    // The window's steps are main-thread state; a worker-thread tool sees the running deploys' count only. The MCP
    // server's threads are not registered with tpp, whose get_id logs an error there: an unregistered thread is never
    // the main one.
    const bool is_main_thread = tpp::this_thread::is_registered() && tpp::this_thread::get_id() == tpp::main_thread::get_id();
    const auto* panel = is_main_thread ? get_deploy_panel(ctx) : nullptr;
    if(deployment::is_deploy_running() || (panel != nullptr && panel->is_deploying()))
    {
        error = "A deploy is running; wait for it to finish (deploy_get_state) before changing the "
                "project or its settings";
        return false;
    }
    return true;
}

void register_deploy_tools(mcp_tool_registry& registry)
{
    registry.add(
        {.name = "deploy_get_state",
         .description =
             "Everything about deploying a profile in one read; profile (default the deploy profile, the one deploys "
             "build) picks which, and deploy_profile names the selected one. profiles lists every profile with its "
             "platform. settings are the deploy settings the profile deploys with (destination folder, runtime "
             "dependencies, run after deploy, cooked assets, debug symbols, packing, the release patched against), "
             "named as deploy_set_settings takes them; overridden lists the ones the profile overrides of the shared "
             "settings. Also the profile's kept releases a deploy can patch, what keeps it from deploying, one "
             "sentence each (usually a missing deploy folder - deploy_set_settings - no startup scene - settings_set "
             "standalone.startup_scene - or assets still compiling), and the progress of the current or last deploy. "
             "For an Android profile it also reports android: whether the editor has its Android player, the Android "
             "SDK and Java found, the application id used, the devices adb listed (each call lists them again in the "
             "background, so call again for a fresh list) and whether a game started by Deploy and Run still runs. "
             "The game's log goes to the editor log ([Device] lines, logs_get_recent).",
         .input_schema_json =
             R"json({"type":"object","properties":{"profile":{"type":"string","description":"The profile to report on; default the deploy profile"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto* pm = get_open_project(ctx, error);
             std::string profile;
             if(pm == nullptr || !read_target_profile(*pm, args, "profile", profile, error))
             {
                 return {.text = error, .is_error = true};
             }
             const auto params = *pm->get_profile_deploy_settings(profile);
             const auto problems = deployment::get_problems(ctx, params);
             const bool is_android = params.deploy_target == deploy_platform::android;
             return {.text = fmt::format(
                         R"({{"deploy_profile":{},"profile":{},"profiles":{},"settings":{},"overridden":{},"releases":{},"can_deploy":{},"problems":{},"deploy":{},"android":{}}})",
                         make_json_string(pm->get_deploy_profile()),
                         make_json_string(profile),
                         profile_names_to_json(*pm),
                         deploy_settings_to_json(params),
                         deploy_overrides_to_json(*pm->get_profiles().find(profile)),
                         strings_to_json_array(deployment::list_project_releases(profile)),
                         bool_to_json(problems.empty()),
                         strings_to_json_array(problems),
                         deploy_progress_json(take_snapshot(ctx)),
                         is_android ? android_state_to_json(ctx, params) : std::string("null")),
                     .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "deploy_set_settings",
         .description =
             "Set deploy settings and save them, then report what still keeps the profile from deploying. "
             "Every argument is checked before anything is written: a refused call changes nothing. "
             "profile names the profile the call writes (default the deploy profile) and leaves the selection alone; "
             "deploy_profile selects the profile deploys build. "
             "scope says where the settings other than location and the profile's own go: \"shared\" (default) "
             "writes them for every profile that does not override them, \"profile\" stores them as overrides of the "
             "profile only. location is always shared; patch_release, desktop_icon, desktop_graphics, steam_*, the "
             "android_* settings and the web_* settings always belong to the profile. steam_app_id, steam_depot_id and steam_account say where deploy_upload_steam "
             "sends a desktop profile's build; steam_branch is the branch it is set live on (empty: none; never "
             "default, which Steam sets live only on its website). written lists where each value went; shadowed lists shared values the profile overrides, so it "
             "keeps deploying with its own (revert them, or pass scope profile). revert lists settings, named as this "
             "tool's arguments, the profile stops overriding. "
             "location is an absolute folder, or one relative to the project folder (default .deploy, stored relative "
             "when it is in the project, outside the folders the editor manages: data, compiled, settings, deploy, "
             "editor, releases, profiles, cache, temp); it is created when missing and must be empty or an earlier "
             "deploy, which a deploy updates in place. Each profile builds into a folder named after it in location; "
             "an Android profile's holds <project>.apk only (the data stays in the editor's build folder), plus "
             "<project>.aab and <project>-native-debug-symbols.zip for Google Play after a release build. "
             "include_debug_symbols ships the scripts' .pdb/.xml so managed exceptions name file and line. "
             "pack_assets (default true) writes the compiled assets into data/<engine|app>/content.pak; off ships them "
             "loose. patch_release (desktop profiles) names a kept release (deploy_keep_release): its packs ship unchanged and "
             "content_p1.pak holds every change since; an empty string makes full builds again. only_used_assets ships "
             "only the project assets the startup scene, the scenes list and the scripts' path literals reach "
             "(deploy_get_content shows the result); include / exclude are folder or asset keys that always / never "
             "ship, the most specific rule winning (exclude on a tie). scenes, include and exclude replace the whole "
             "list; keys are stored as the project spells them, and keys that name nothing come back as warnings. "
             "android_device is an adb serial from deploy_get_state's device list, used by run_after_deploy and not "
             "saved. android_texture_compression picks the formats the profile's textures are cooked to (astc "
             "default, etc2, or bc: the desktop formats, which ship the editor's own files and which only some "
             "Android GPUs read). web_graphics picks the graphics APIs a web profile renders with (webgpu default; "
             "webgpu_then_webgl2: WebGPU where the browser offers it, WebGL 2 elsewhere, cooking the shaders for both; "
             "webgl2). For webgpu_then_webgl2: web_fallback_notice says what the page tells the player when WebGL 2 "
             "stands in for WebGPU (tell default: a notice once per game and reason; ask: a screen before the download "
             "that offers to continue; silent: the console only), web_help_link is a page the notices link to on "
             "turning WebGPU on (empty: the page's own advice), and web_run_graphics is the API Deploy "
             "and Run and the public link start the build with (automatic default: the page chooses; webgpu; webgl2). "
             "web_texture_compression picks the formats a web profile's textures are cooked to (bc default, for the browsers "
             "of computers; astc for phones and tablets; etc2), and web_phone_texture_compression gives a packed web "
             "build a second set for browsers whose GPU does not read the first (astc default; the same format ships "
             "one set). web_lowers_settings_on_phones (default true) runs the game in the browsers of phones and "
             "tablets with the profile's settings lowered to a new Android profile's starting values (the textures and "
             "materials stay as the profile cooks them). Omitted fields keep their value.",
         .input_schema_json =
             R"json({"type":"object","properties":{"profile":{"type":"string","description":"The profile this call writes (its overrides, patch_release, desktop_icon, desktop_graphics, steam_*, android_*, web_*, revert); default the deploy profile. Does not change the deploy profile"},"deploy_profile":{"type":"string","description":"Select the profile deploys build, as the Deploy window's profile picker does"},"scope":{"type":"string","enum":["shared","profile"],"description":"Where the settings other than location and the profile's own go; default shared"},"revert":{"type":"array","items":{"type":"string"},"description":"Settings, named as this tool's arguments (e.g. pack_assets), the profile stops overriding"},"android_texture_compression":{"type":"string","enum":)json" + enum_names_json<deploy_texture_compression>() + R"json(},"web_graphics":{"type":"string","enum":)json" + enum_names_json<web_graphics>() + R"json(,"description":"Web profiles: the graphics APIs the game renders with; webgpu_then_webgl2 also cooks the WebGL 2 shaders"},"web_fallback_notice":{"type":"string","enum":)json" + enum_names_json<web_fallback_notice>() + R"json(,"description":"Web profiles: what the page tells the player when WebGL 2 stands in for WebGPU"},"web_help_link":{"type":"string","description":"Web profiles: a page on turning WebGPU on that the notices link to; empty for the page's own advice"},"web_run_graphics":{"type":"string","enum":)json" + enum_names_json<web_run_graphics>() + R"json(,"description":"Web profiles: the API Deploy and Run and the public link start a webgpu_then_webgl2 build with"},"web_texture_compression":{"type":"string","enum":)json" + enum_names_json<deploy_texture_compression>() + R"json(,"description":"Web profiles: the formats the project's textures are cooked to"},"web_phone_texture_compression":{"type":"string","enum":)json" + enum_names_json<deploy_texture_compression>() + R"json(,"description":"Web profiles: a second texture set for browsers whose GPU does not read web_texture_compression's; the same format ships one set"},"web_lowers_settings_on_phones":{"type":"boolean","description":"Web profiles: run with the profile's settings lowered to a phone's starting values in the browsers of phones and tablets; default true"},"android_application_id":{"type":"string","description":"e.g. com.company.game; empty: com.<company>.<product>, made from the product settings and following them"},"android_permissions":{"type":"object","properties":{"internet":{"type":"boolean"},"network_state":{"type":"boolean"},"vibrate":{"type":"boolean"},"microphone":{"type":"boolean"},"camera":{"type":"boolean"},"location":{"type":"boolean"},"notifications":{"type":"boolean"},"other":{"type":"array","items":{"type":"string"},"description":"Further permissions by name; a name without a dot gets android.permission. in front"}},"description":"The permissions the manifest asks for; a partial object changes only what it names. Defaults: internet and vibrate on"},"android_version_code":{"type":"integer","minimum":1,"maximum":2100000000,"description":"Google Play takes 1 to 2100000000"},"android_orientation":{"type":"string","enum":)json" + enum_names_json<android_orientation>() + R"json(},"android_icon":{"type":["string","null"],"description":"Key or uid of a texture the launcher icon is made from, square at best; null or empty for the engine's logo"},"android_icon_background":{"type":"array","items":{"type":"number","minimum":0,"maximum":1},"minItems":3,"maxItems":3,"description":"[r,g,b] from 0 to 1: the opaque color behind the icon's image; default white"},"desktop_icon":{"type":["string","null"],"description":"Desktop profiles: key or uid of a texture the executable's icon is made from (Windows), square at best; null or empty for the engine's logo"},"desktop_graphics":{"type":"object","properties":{"direct3d12":{"type":"boolean"},"direct3d11":{"type":"boolean"},"metal":{"type":"boolean"},"vulkan":{"type":"boolean"},"opengl":{"type":"boolean"}},"description":"Desktop profiles: the graphics APIs the build ships shaders for (Windows: direct3d12, direct3d11, vulkan, opengl; Linux: vulkan, opengl; macOS: metal, vulkan); a partial object changes only what it names. All true (the default) ships every API of the platform; with some false the build is smaller and the game starts only the others, the first that starts on the player's computer"},"steam_app_id":{"type":"integer","minimum":0,"description":"Desktop profiles: the game's Steamworks app id; 0: not uploaded"},"steam_depot_id":{"type":"integer","minimum":0,"description":"Desktop profiles: the depot of the operating system the profile builds for"},"steam_account":{"type":["string","null"],"description":"Desktop profiles: the Steam account that uploads, logged in once in a terminal with steamcmd +login <account>; null or empty clears it"},"steam_branch":{"type":["string","null"],"description":"Desktop profiles: the branch the uploaded build is set live on, such as beta; null or empty for none"},"android_release":{"type":"boolean","description":"A release package signed with android_keystore (passwords from UNRAVEL_KEYSTORE_PASSWORD / UNRAVEL_KEY_PASSWORD); default false, a debug package"},"android_keystore":{"type":"string"},"android_key_alias":{"type":"string"},"android_additions":{"type":"string","description":"Android profiles: a folder with parts the package takes as they are (AndroidManifest.xml merged into the game's, java, res, libs, jniLibs/arm64-v8a, dependencies.txt with one Maven library per line); relative to the project folder; empty for none"},"android_device":{"type":"string","description":"adb serial of the device run_after_deploy installs on"},"location":{"type":"string","description":"Destination folder: absolute, or relative to the project folder such as .deploy; empty sets the default, .deploy"},"deploy_dependencies":{"type":"boolean"},"run_after_deploy":{"type":"boolean"},"run_arguments":{"type":"string","description":"Command line options run_after_deploy starts the game with, separated by spaces, e.g. --gfx-stats (graphics statistics overlay) or --novsync"},"extra_files":{"type":"string","description":"A folder whose files ship with the build as they are, at the same places under the build's top (a library beside the executable; on the web an index.html replaces the loading page); relative to the project folder; empty for none"},"post_command":{"type":"string","description":"A command run through the system's command interpreter in the build's folder once the build is whole (on Android before the install); it reads UNRAVEL_DEPLOY_FOLDER, UNRAVEL_DEPLOY_PROFILE, UNRAVEL_DEPLOY_PLATFORM and UNRAVEL_DEPLOY_VERSION, and a failing command fails the deploy; empty for none"},"cook_assets":{"type":"boolean"},"include_debug_symbols":{"type":"boolean","description":"Ship the script libraries' .pdb and .xml files; default false"},"trim_framework":{"type":"boolean","description":"Leave out the .NET framework libraries that neither the script libraries nor the script bridge reference, which makes the build smaller; a library scripts load by a name built at run time must be in kept_assemblies; default false"},"kept_assemblies":{"type":"string","description":"Framework libraries a trimmed build keeps whatever references them, by name, separated by spaces or commas, e.g. System.Data.Common"},"pack_assets":{"type":"boolean","description":"Pack the compiled assets into one compressed file per protocol; default true"},"patch_release":{"type":"string","description":"Desktop profiles: a kept release to patch; empty for a full build"},"only_used_assets":{"type":"boolean","description":"Ship only the project assets the scenes and scripts use; default false (everything)"},"scenes":{"type":"array","items":{"type":"string"},"description":"Scene keys the game loads besides the startup scene, e.g. app:/data/levels/two.spfb"},"include":{"type":"array","items":{"type":"string"},"description":"Folder or asset keys that always ship"},"exclude":{"type":"array","items":{"type":"string"},"description":"Folder or asset keys that never ship"},"create_location":{"type":"boolean","description":"Create the destination folder when it does not exist; default true"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             // Every argument is checked before anything changes: a refused call leaves the settings as they were.
             std::string error;
             auto* pm = get_open_project(ctx, error);
             if(pm == nullptr || !require_not_deploying(ctx, error) || !refuse_platform_argument(args, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::string deploy_profile;
             if(!read_target_profile(*pm, args, "deploy_profile", deploy_profile, error))
             {
                 return {.text = error, .is_error = true};
             }
             // A call that selects a profile writes that one unless it names another.
             std::string profile = deploy_profile;
             if(!read_profile_argument(*pm, args, "profile", profile, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::string scope = "shared";
             read_string(args, "scope", scope);
             if(scope != "shared" && scope != "profile")
             {
                 return {.text = fmt::format("scope must be shared or profile, not '{}'.", scope), .is_error = true};
             }
             const bool is_profile_scope = scope == "profile";
             std::vector<deploy_revert> reverts;
             if(!read_revert_argument(args, reverts, error))
             {
                 return {.text = error, .is_error = true};
             }
             const auto* found = pm->get_profiles().find(profile);
             const auto scoped = get_scoped_settings_given(args);
             std::string patch_release;
             const bool has_patch_release = read_string(args, "patch_release", patch_release);
             const bool writes_overrides = (is_profile_scope && !scoped.empty()) || has_patch_release || !reverts.empty();
             if(writes_overrides && found->deploy.is_unreadable())
             {
                 return {.text = fmt::format("Profile {}'s deploy.cfg could not be read. Mend or delete the file, then open "
                                             "the project again to change what it overrides.",
                                             profile),
                         .is_error = true};
             }
             auto shared = pm->get_deploy_settings();
             auto params = is_profile_scope ? *pm->get_profile_deploy_settings(profile) : shared;
             read_bool(args, "deploy_dependencies", params.deploy_dependencies);
             read_bool(args, "run_after_deploy", params.deploy_and_run);
             read_string(args, "run_arguments", params.deploy_run_arguments);
             std::string extra_files;
             if(read_string(args, "extra_files", extra_files))
             {
                 params.deploy_extra_files = fs::from_utf8_string(extra_files);
             }
             read_string(args, "post_command", params.deploy_post_command);
             read_bool(args, "cook_assets", params.deploy_cooked_assets);
             read_bool(args, "include_debug_symbols", params.deploy_debug_symbols);
             read_bool(args, "trim_framework", params.deploy_trim_framework);
             read_string(args, "kept_assemblies", params.deploy_kept_assemblies);
             read_bool(args, "pack_assets", params.deploy_packed_assets);
             read_bool(args, "only_used_assets", params.deploy_only_used_assets);
             auto android = found->android;
             bool has_android_settings = false;
             auto desktop = found->desktop;
             bool has_desktop_settings = false;
             auto web = found->web;
             bool has_web_settings = false;
             std::string device;
             const bool has_device = read_string(args, "android_device", device);
             if(!read_android_settings(ctx, args, android, has_android_settings, error) ||
                !read_desktop_settings(ctx, args, desktop, has_desktop_settings, error) ||
                !read_web_settings(args, web, has_web_settings, error) ||
                !read_key_list(args, "scenes", params.deploy_scenes, error) ||
                !read_key_list(args, "include", params.deploy_included, error) ||
                !read_key_list(args, "exclude", params.deploy_excluded, error))
             {
                 return {.text = error, .is_error = true};
             }
             if(has_android_settings && found->platform != deploy_platform::android)
             {
                 return {.text = fmt::format("Profile {} is no Android profile: android_* settings belong to an Android "
                                             "profile (pass profile).",
                                             profile),
                         .is_error = true};
             }
             if(has_patch_release && !patch_release.empty() && found->platform != deploy_platform::desktop)
             {
                 return {.text = fmt::format("Profile {} is no desktop profile: patches are for desktop profiles, since "
                                             "an Android package and a web build always carry every pack whole.",
                                             profile),
                         .is_error = true};
             }
             if(has_desktop_settings && found->platform != deploy_platform::desktop)
             {
                 return {.text = fmt::format("Profile {} is no desktop profile: desktop_icon, desktop_graphics and steam_* "
                                             "belong to a desktop profile (pass profile).",
                                             profile),
                         .is_error = true};
             }
             if(has_web_settings && found->platform != deploy_platform::web)
             {
                 return {.text = fmt::format("Profile {} is no web profile: the web_* settings belong to a web profile (pass profile).",
                                             profile),
                         .is_error = true};
             }
             std::string location;
             const bool has_location = read_string(args, "location", location);
             if(has_location && location.empty())
             {
                 location = DEFAULT_DEPLOY_LOCATION;
             }
             if(has_location)
             {
                 bool create_location = true;
                 read_bool(args, "create_location", create_location);
                 if(!apply_location(shared.deploy_location, location, create_location, error))
                 {
                     return {.text = error, .is_error = true};
                 }
             }
             params.deploy_location = shared.deploy_location;
             // Walking the project's content is slow: done only when the call names scenes or rules.
             const bool has_keys = args["scenes"].error() == simdjson::SUCCESS ||
                                   args["include"].error() == simdjson::SUCCESS ||
                                   args["exclude"].error() == simdjson::SUCCESS;
             const auto warnings = has_keys ? normalize_deploy_keys(ctx, params, profile) : std::vector<std::string>{};

             // The shared location and device, the scope's settings, the profile's own, then the selection.
             std::vector<std::string> written_shared;
             std::vector<std::string> written_profile;
             pm->get_deploy_settings().deploy_location = shared.deploy_location;
             if(!location.empty())
             {
                 written_shared.emplace_back("location");
             }
             if(has_device)
             {
                 pm->get_deploy_settings().android_device = device;
             }
             if(is_profile_scope)
             {
                 if(!pm->save_deploy_settings())
                 {
                     return {.text = "The deploy settings were not saved: deploy/deploy.cfg holds settings from before profiles that could not be "
                                     "backed up (copy the file aside and open the project again), or the file could not be written", .is_error = true};
                 }
                 if(auto overridden = pm->override_profile_deploy(ctx, profile, params); !overridden.is_ok())
                 {
                     return {.text = overridden.error, .is_error = true};
                 }
                 written_profile.insert(written_profile.end(), scoped.begin(), scoped.end());
             }
             else
             {
                 params.deploy_patch_release = pm->get_deploy_settings().deploy_patch_release;
                 params.android_device = pm->get_deploy_settings().android_device;
                 params.profile.clear();
                 params.android = {};
                 params.desktop = {};
                 params.web = {};
                 pm->get_deploy_settings() = params;
                 if(!pm->save_deploy_settings())
                 {
                     return {.text = "The deploy settings were not saved: deploy/deploy.cfg holds settings from before profiles that could not be "
                                     "backed up (copy the file aside and open the project again), or the file could not be written", .is_error = true};
                 }
                 written_shared.insert(written_shared.end(), scoped.begin(), scoped.end());
             }
             if(has_patch_release)
             {
                 auto resolved = *pm->get_profile_deploy_settings(profile);
                 resolved.deploy_patch_release = patch_release;
                 if(auto overridden = pm->override_profile_deploy(ctx, profile, resolved); !overridden.is_ok())
                 {
                     return {.text = overridden.error, .is_error = true};
                 }
                 written_profile.emplace_back("patch_release");
             }
             std::vector<std::string> reverted;
             for(const auto& revert : reverts)
             {
                 if(auto result = pm->revert_profile_deploy(ctx, profile, revert.path); !result.is_ok())
                 {
                     return {.text = result.error, .is_error = true};
                 }
                 reverted.push_back(revert.name);
             }
             if(has_android_settings)
             {
                 if(auto changed = pm->set_profile_android(ctx, profile, android); !changed.is_ok())
                 {
                     return {.text = changed.error, .is_error = true};
                 }
                 written_profile.emplace_back("android");
             }
             if(has_desktop_settings)
             {
                 if(auto changed = pm->set_profile_desktop(ctx, profile, desktop); !changed.is_ok())
                 {
                     return {.text = changed.error, .is_error = true};
                 }
                 written_profile.emplace_back("desktop");
             }
             if(has_web_settings)
             {
                 if(auto changed = pm->set_profile_web(ctx, profile, web); !changed.is_ok())
                 {
                     return {.text = changed.error, .is_error = true};
                 }
                 written_profile.emplace_back("web");
             }
             if(deploy_profile != pm->get_deploy_profile())
             {
                 if(auto selected = pm->set_deploy_profile(deploy_profile); !selected.is_ok())
                 {
                     return {.text = selected.error, .is_error = true};
                 }
             }

             const auto* written_to = pm->get_profiles().find(profile);
             std::vector<std::string> shadowed;
             std::copy_if(written_shared.begin(),
                          written_shared.end(),
                          std::back_inserter(shadowed),
                          [written_to](const std::string& name)
                          {
                              return written_to->deploy.is_overridden(find_deploy_setting_path(name));
                          });
             const auto request = *pm->get_profile_deploy_settings(profile);
             const auto problems = deployment::get_problems(ctx, request);
             return {.text = fmt::format(
                         R"({{"ok":true,"deploy_profile":{},"profile":{},"written":{{"shared":{},"profile":{}}},"shadowed":{},"reverted":{},"settings":{},"overridden":{},"warnings":{},"problems":{}}})",
                         make_json_string(pm->get_deploy_profile()),
                         make_json_string(profile),
                         strings_to_json_array(written_shared),
                         strings_to_json_array(written_profile),
                         strings_to_json_array(shadowed),
                         strings_to_json_array(reverted),
                         deploy_settings_to_json(request),
                         deploy_overrides_to_json(*written_to),
                         strings_to_json_array(warnings),
                         strings_to_json_array(problems)),
                     .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::destructive,
         .idempotent = true});

    registry.add(
        {.name = "deploy_keep_release",
         .description =
             "Keep a desktop profile's packed build in its deploy folder as a release (in the project's "
             "releases/<profile>/<name>), so later deploys of the profile with patch_release set to its name ship "
             "only a patch for it (content_p1.pak) beside its unchanged packs. profile defaults to the deploy profile. "
             "name defaults to the product version (settings app.version). Needs a full packed deploy of the profile "
             "in its folder; refuses a name already kept.",
         .input_schema_json =
             R"json({"type":"object","properties":{"name":{"type":"string","description":"Release name; default the product version"},"profile":{"type":"string","description":"Default the deploy profile"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto* pm = get_open_project(ctx, error);
             std::string profile;
             if(pm == nullptr || !require_not_deploying(ctx, error) || !read_target_profile(*pm, args, "profile", profile, error))
             {
                 return {.text = error, .is_error = true};
             }
             const auto request = *pm->get_profile_deploy_settings(profile);
             std::string name;
             if(!read_string(args, "name", name) || name.empty())
             {
                 name = deployment::get_default_release_name(ctx, request.profile);
             }
             const auto result = deployment::keep_project_release(request, name);
             if(!result.is_ok())
             {
                 return {.text = result.error, .is_error = true};
             }
             return {.text = fmt::format(R"({{"ok":true,"profile":{},"release":{},"folder":{},"releases":{}}})",
                                         make_json_string(request.profile),
                                         make_json_string(name),
                                         make_json_string(fs::to_utf8_string(deployment::get_project_release_folder(request.profile, name))),
                                         strings_to_json_array(deployment::list_project_releases(request.profile))),
                     .is_error = false};
         },
         .mutates_scene = false});

    registry.add(
        {.name = "deploy_get_content",
         .description =
             "What a deploy of a profile (default the deploy profile) ships of the project's and the engine's assets, "
             "as the Deploy window's Content tab shows it: finds what "
             "the startup scene, the scenes list (deploy_set_settings scenes) and the scripts' path literals use, "
             "directly or through other assets, then applies the include / exclude rules and only_used_assets. "
             "Returns counts and sizes, deploy scenes no longer in the project, named_folders: folders scripts build "
             "asset paths in at run time, each with those scripts (worth an include rule), and one entry per asset: ships, reason (scene, referenced, named_in_script, "
             "engine, included, excluded, unused), used_by (what led to it) and compiled size, plus orphan_rules: rules on "
             "keys that name nothing in the project (deploy_set_settings drops them when given the lists without "
             "them). Engine assets are listed too (folder engine:/data): they ship whole, but for engine:/data/fonts and "
             "engine:/data/ui, whose assets ship when the game uses them or the engine loads them (reason engine). The "
             "walk runs off the main thread.",
         .input_schema_json =
             R"json({"type":"object","properties":{"profile":{"type":"string","description":"Default the deploy profile"},"folder":{"type":"string","description":"Only assets in this folder (or this one asset), e.g. app:/data/levels"},"show":{"type":"string","enum":["all","shipped","left_out","changed"],"description":"Default all; changed = assets under an include or exclude rule"},"offset":{"type":"integer","minimum":0},"limit":{"type":"integer","minimum":1,"maximum":2000,"description":"Default 200"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             constexpr int64_t default_limit = 200;
             constexpr int64_t max_limit = 2000;
             std::string folder;
             if(read_string(args, "folder", folder) && !folder.empty())
             {
                 folder = deployment::normalize_key(folder);
             }
             std::string show = "all";
             read_string(args, "show", show);
             deployment::content_filter filter{};
             if(!deployment::parse_filter(show, filter))
             {
                 return {.text = "show must be all, shipped, left_out or changed, not '" + show + "'", .is_error = true};
             }
             const auto offset = static_cast<size_t>(read_clamped_int64(args, "offset", 0, 0));
             const auto limit = static_cast<size_t>(std::min(read_clamped_int64(args, "limit", default_limit, 1), max_limit));
             std::string error;
             auto request = ctx.get_cached<mcp_manager>().invoke_on_main(
                 [&ctx, &error, &args]() -> hpp::optional<content_request>
                 {
                     auto* pm = get_open_project(ctx, error);
                     std::string profile;
                     if(pm == nullptr || !read_target_profile(*pm, args, "profile", profile, error))
                     {
                         return hpp::nullopt;
                     }
                     const auto request = *pm->get_profile_deploy_settings(profile);
                     const auto shipped_settings = pm->get_profile_settings(request.profile);
                     return content_request{deployment::make_project_content_source(ctx.get_cached<asset_manager>(), shipped_settings),
                                            request,
                                            shipped_settings.standalone.startup_scene.id()};
                 });
             if(!request || !*request)
             {
                 return {.text = error.empty() ? "Timed out reading the project on the main thread" : error, .is_error = true};
             }
             const auto& params = (*request)->params;
             const auto content = deployment::detect_content((*request)->source, params, (*request)->startup_scene);
             if(!folder.empty() && !content.has_folder(folder) && content.find(folder) == nullptr)
             {
                 return {.text = "folder " + folder + " names no folder or asset of the project", .is_error = true};
             }
             size_t shipped = 0;
             std::uint64_t size = 0;
             std::uint64_t shipped_size = 0;
             size_t listed = 0;
             std::string entries = "[";
             for(const auto& entry : content.entries)
             {
                 const bool is_shipped = deployment::is_shipped(params, entry);
                 shipped += is_shipped ? 1 : 0;
                 size += entry.size;
                 shipped_size += is_shipped ? entry.size : 0;
                 if(!is_content_listed(params, entry, folder, filter))
                 {
                     continue;
                 }
                 if(listed >= offset && listed < offset + limit)
                 {
                     entries += (entries.size() > 1 ? "," : "") + content_entry_to_json(params, entry);
                 }
                 ++listed;
             }
             entries += "]";
             return {.text = fmt::format(
                         R"({{"only_used_assets":{},"assets":{},"shipped":{},"left_out":{},"size":{},"shipped_size":{},"missing_scenes":{},"named_folders":{},"orphan_rules":{},"listed":{},"offset":{},"entries":{}}})",
                         bool_to_json(params.deploy_only_used_assets),
                         content.entries.size(),
                         shipped,
                         content.entries.size() - shipped,
                         size,
                         shipped_size,
                         strings_to_json_array(content.missing_scenes),
                         named_folders_to_json(content.named_folders),
                         strings_to_json_array(deployment::find_orphan_rules(params, content)),
                         listed,
                         offset,
                         entries),
                     .is_error = false};
         },
         .mutates_scene = false,
         .requires_main_thread = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "deploy_remove_release",
         .description =
             "Delete a kept release's packs of a profile (default the deploy profile; deploy_get_state lists its "
             "releases). Patches can no longer be made for it; when the profile's patch_release names it, "
             "patch_release is cleared and its deploys make full builds again.",
         .input_schema_json =
             R"json({"type":"object","properties":{"name":{"type":"string","description":"The release to delete"},"profile":{"type":"string","description":"Default the deploy profile"}},"required":["name"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto* pm = get_open_project(ctx, error);
             std::string profile;
             if(pm == nullptr || !require_not_deploying(ctx, error) || !read_target_profile(*pm, args, "profile", profile, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::string name;
             read_string(args, "name", name);
             const auto result = deployment::remove_project_release(ctx, profile, name);
             if(!result.is_ok())
             {
                 return {.text = result.error, .is_error = true};
             }
             // The profile stops patching the removed release; a profile file that could not be written still names it.
             std::vector<std::string> warnings;
             if(const auto resolved = pm->get_profile_deploy_settings(profile); resolved && resolved->deploy_patch_release == name)
             {
                 warnings.push_back("The release is removed, but " + profile + " still names it as patch_release (its "
                                    "settings could not be saved); deploy_set_settings patch_release \"\" clears it");
             }
             return {.text = fmt::format(R"({{"ok":true,"removed":{},"releases":{}}})",
                                         make_json_string(name),
                                         strings_to_json_array(deployment::list_project_releases(profile))),
                     .is_error = false,
                     .warnings = std::move(warnings)};
         },
         .mutates_scene = false,
         .effect = tool_effect::destructive});

    registry.add(
        {.name = "deploy_start",
         .description =
             "Build the game into the deploy folder, as the editor's Deploy does. The folder must be empty or an "
             "earlier deploy, which is updated in place: unchanged files and pack entries are kept, files the "
             "build no longer ships are removed. Needs a deploy location and a startup scene: call "
             "deploy_get_state first. Waits for running asset and script "
             "compiles first, then for the deploy, up to wait_ms in all (default 180000); on timeout the deploy "
             "keeps running and deploy_get_state reports it. Assets without a compiled file fail the deploy before "
             "the folder is touched, named in failed_steps. Refuses play mode. It deploys the deploy profile, or the "
             "profile given, which becomes the deploy profile. For an Android profile the last step builds "
             "<project>.apk with Gradle from the editor's Android player; run_after_deploy then installs and starts "
             "it on android_device, and the game's log goes to the editor log ([Device] lines). A release build also "
             "writes <project>.aab and <project>-native-debug-symbols.zip for Google Play and raises the profile's "
             "android_version_code by one for the next build; only debug packages read run_arguments. A web profile "
             "builds a folder for a web server: the browser player from the editor's players/web (the engine build "
             "makes it) beside the data and data_manifest.json; run_after_deploy serves that folder on this computer "
             "until the editor closes and opens it in the default browser. Textures the profile compiles differently "
             "from the editor (its formats, its defaults) are cooked first (Cooking Textures and Cooking Engine "
             "Textures), so are audio clips (Cooking Audio: its audio default, a clip's own compression for its "
             "platform), Video Clips for a browser (Cooking Video: the source file, which the page's video element "
             "plays), Foliage components' instances (Cooking Foliage: without the plants the profile's foliage "
             "Density Scale leaves out), destructibles cut into fewer pieces where the profile's Physics > Max "
             "Destructible Pieces is below what the editor cut (Cooking Destructibles) and shaders for a renderer the "
             "editor does not compile for (Cooking Shaders: WGSL and, with web_graphics webgpu_then_webgl2 or webgl2, GLSL ES for the web); all are kept in the project's "
             "cache/profiles/<profile> for its next deploys. A profile that turns on graphics.cluster_rendering also "
             "ships the clusters of its static meshes (Cooking Clusters), which are kept beside the compiled meshes.",
         .input_schema_json =
             R"json({"type":"object","properties":{"location":{"type":"string","description":"Deploy folder, absolute or relative to the project folder; the profile builds into <location>/<profile>. Also saved into the deploy settings. Optional when already set"},"run_after_deploy":{"type":"boolean","description":"For this deploy only"},"profile":{"type":"string","description":"The profile to deploy; it becomes the deploy profile. An Android profile builds an .apk; with run_after_deploy it is installed and started on android_device"},"android_device":{"type":"string","description":"adb serial from deploy_get_state's android.devices"},"android_replace_installed":{"type":"boolean","description":"When the game on the device was signed with another key (debug vs release), uninstall it first, which removes its saved data; default false reports android.install_conflict instead"},"wait_ms":{"type":"integer","minimum":1000,"maximum":900000}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& mcp = ctx.get_cached<mcp_manager>();

             std::string location;
             read_string(args, "location", location);
             std::string argument_error;
             if(!refuse_platform_argument(args, argument_error))
             {
                 return {.text = argument_error, .is_error = true};
             }
             std::string profile;
             read_string(args, "profile", profile);
             if(!profile.empty())
             {
                 const auto checked = mcp.invoke_on_main(
                     [&ctx, &args]() -> std::string
                     {
                         std::string error;
                         std::string named;
                         auto* pm = get_open_project(ctx, error);
                         if(pm != nullptr)
                         {
                             read_profile_argument(*pm, args, "profile", named, error);
                         }
                         return error;
                     });
                 if(checked && !checked->empty())
                 {
                     return {.text = *checked, .is_error = true};
                 }
             }
             std::string android_device;
             const bool has_device = read_string(args, "android_device", android_device);
             bool replace_installed = false;
             read_bool(args, "android_replace_installed", replace_installed);
             // The device check below reads the last listing, which this call may be the first of; only an Android deploy
             // asks adb for it.
             const auto is_android = mcp.invoke_on_main(
                 [&ctx, &profile]() -> bool
                 {
                     std::string error;
                     auto* pm = get_open_project(ctx, error);
                     const auto* found = pm != nullptr ? pm->get_profiles().find(profile.empty() ? pm->get_deploy_profile() : profile)
                                                       : nullptr;
                     return found != nullptr && found->platform == deploy_platform::android;
                 });
             if(is_android && *is_android && (has_device || !deployment::has_listed_android_devices()))
             {
                 deployment::update_android_devices();
             }
             bool run_after_deploy = false;
             const bool has_run_flag = read_bool(args, "run_after_deploy", run_after_deploy);
             const auto timeout =
                 read_timeout_ms(args, k_default_deploy_timeout_ms, k_max_deploy_timeout_ms, "wait_ms");
             const auto deadline = std::chrono::steady_clock::now() + timeout;

             // A deploy needs the compiler idle - it is one of the deploy problems - so wait here as a
             // user would for the Deploy button to enable. On timeout the start below reports it.
             while(std::chrono::steady_clock::now() < deadline)
             {
                 auto pending = mcp.invoke_on_main(
                     [&ctx]() -> std::string
                     {
                         return deployment::get_pending_compile_reason(ctx);
                     });
                 if(!pending || pending->empty())
                 {
                     break;
                 }
                 std::this_thread::sleep_for(k_deploy_poll_interval);
             }

             auto start = mcp.invoke_on_main(
                 [&ctx, location, run_after_deploy, has_run_flag, profile, android_device, has_device, replace_installed]() -> tool_result
                 {
                     std::string error;
                     if(!require_not_play_mode(ctx, error))
                     {
                         return {.text = error, .is_error = true};
                     }
                     auto* pm = get_open_project(ctx, error);
                     auto* panel = get_deploy_panel(ctx);
                     if(pm == nullptr || panel == nullptr)
                     {
                         return {.text = pm == nullptr ? error : "Deploy window unavailable", .is_error = true};
                     }
                     if(panel->is_deploying())
                     {
                         return {.text = "A deploy is already running; poll deploy_get_state", .is_error = true};
                     }

                     if(!profile.empty())
                     {
                         if(auto selected = pm->set_deploy_profile(profile); !selected.is_ok())
                         {
                             return {.text = selected.error, .is_error = true};
                         }
                     }
                     auto& shared = pm->get_deploy_settings();
                     if(!location.empty() && !apply_location(shared.deploy_location, location, true, error))
                     {
                         return {.text = error, .is_error = true};
                     }
                     if(has_device)
                     {
                         shared.android_device = android_device;
                     }
                     pm->save_deploy_settings();
                     auto params = pm->get_deploy_request();
                     // For this deploy only: run it or not, and whether it may uninstall the game from the device.
                     if(has_run_flag)
                     {
                         params.deploy_and_run = run_after_deploy;
                     }
                     params.android_replace_installed = replace_installed;

                     const auto problems = deployment::get_problems(ctx, params);
                     if(!problems.empty())
                     {
                         return {.text = fmt::format(R"({{"ok":false,"problems":{}}})",
                                                     strings_to_json_array(problems)),
                                 .is_error = true};
                     }
                     if(!panel->start_deploy(ctx, params))
                     {
                         return {.text = "The deploy did not start; see logs_get_recent", .is_error = true};
                     }
                     return {.text = fmt::format(R"({{"started":true,"steps":{}}})", panel->get_jobs().size()),
                             .is_error = false};
                 },
                 std::chrono::milliseconds(30000));

             if(!start)
             {
                 return {.text = "Timed out starting the deploy on the main thread", .is_error = true};
             }
             if(start->is_error)
             {
                 return *start;
             }

             return make_jobs_result(wait_for_panel_jobs(ctx, mcp, deadline));
         },
         .mutates_scene = false,
         .requires_main_thread = false,
         .effect = tool_effect::destructive,
         .former_names = {"project_deploy"},
         .former_arguments = {{"timeout_ms", "wait_ms"}}});

    registry.add(
        {.name = "deploy_cancel",
         .description =
             "Stop the running deploy, as the Deploy window's Cancel Deploy does: steps that have not started are "
             "skipped, the cooks stop between two assets and an Android package build is ended. Returns at once; "
             "deploy_get_state reports the steps as they end, each stopped one failed with \"Cancelled.\". The folder "
             "keeps an unfinished build, which deploy_keep_release and deploy_upload_steam refuse until the profile "
             "is deployed again. An error when no deploy runs.",
         .input_schema_json = R"json({"type":"object","properties":{}})json",
         .handler =
             [](rtti::context&, const simdjson::dom::object&) -> tool_result
         {
             if(!deployment::is_deploy_running())
             {
                 return {.text = "No deploy is running.", .is_error = true};
             }
             deployment::cancel_deploy();
             return {.text = R"({"ok":true,"cancelling":true})", .is_error = false};
         },
         .mutates_scene = false,
         .requires_main_thread = false,
         .effect = tool_effect::changes,
         .idempotent = true});

    registry.add(
        {.name = "deploy_upload_steam",
         .description =
             "Upload a desktop profile's build in its deploy folder to Steam, as the Deploy window's Upload to Steam "
             "does. steamcmd (Editor Settings > External Tools, or the one on PATH) logs in the profile's steam_account "
             "with the login it keeps from an earlier one in a terminal (steamcmd +login <account>; no password is ever "
             "passed), uploads every file of the folder but the deploy's build.stamp and logs left by --log-here to "
             "steam_depot_id of steam_app_id, "
             "and sets the build live on steam_branch when it names one (deploy_set_settings sets them). Deploy the "
             "profile first (deploy_start). profile defaults to the deploy profile. Waits up to wait_ms (default "
             "180000); on timeout the upload keeps running and deploy_get_state reports it. steamcmd's output goes to "
             "the editor log ([steamcmd] lines, logs_get_recent); a failed step quotes its last lines.",
         .input_schema_json =
             R"json({"type":"object","properties":{"profile":{"type":"string","description":"The desktop profile to upload; default the deploy profile"},"wait_ms":{"type":"integer","minimum":1000,"maximum":900000}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& mcp = ctx.get_cached<mcp_manager>();
             const auto timeout = read_timeout_ms(args, k_default_deploy_timeout_ms, k_max_deploy_timeout_ms, "wait_ms");
             const auto deadline = std::chrono::steady_clock::now() + timeout;
             auto start = mcp.invoke_on_main(
                 [&ctx, &args]() -> tool_result
                 {
                     std::string error;
                     auto* pm = get_open_project(ctx, error);
                     std::string profile;
                     if(pm == nullptr || !require_not_deploying(ctx, error) ||
                        !read_target_profile(*pm, args, "profile", profile, error))
                     {
                         return {.text = error, .is_error = true};
                     }
                     auto* panel = get_deploy_panel(ctx);
                     if(panel == nullptr)
                     {
                         return {.text = "Deploy window unavailable", .is_error = true};
                     }
                     const auto params = *pm->get_profile_deploy_settings(profile);
                     if(const auto problem = deployment::get_steam_upload_problem(ctx, params); !problem.empty())
                     {
                         return {.text = problem, .is_error = true};
                     }
                     if(!panel->start_steam_upload(ctx, params))
                     {
                         return {.text = "The upload did not start; see logs_get_recent", .is_error = true};
                     }
                     return {.text = "started", .is_error = false};
                 },
                 std::chrono::milliseconds(30000));
             if(!start)
             {
                 return {.text = "Timed out starting the upload on the main thread", .is_error = true};
             }
             if(start->is_error)
             {
                 return *start;
             }
             return make_jobs_result(wait_for_panel_jobs(ctx, mcp, deadline));
         },
         .mutates_scene = false,
         .requires_main_thread = false,
         .effect = tool_effect::destructive,
         .open_world = true,
         .former_arguments = {{"timeout_ms", "wait_ms"}}});

    registry.add(
        {.name = "deploy_share_web",
         .description =
             "Share a web profile's last deploy at a public HTTPS link, as the Deploy window's Share Public Link does: "
             "the editor serves the profile's folder (deploy it first, deploy_start) and cloudflared (Editor Settings "
             "> External Tools, else the one on PATH or where its installer puts it) opens a Cloudflare quick tunnel to "
             "it, a new https://<name>.trycloudflare.com address each time. Anyone with the link can play until action "
             "stop or the editor closes; a new address may take a few seconds to resolve. action share (default) waits "
             "up to wait_ms (default 30000) for the tunnel to connect, stop ends it, status reports it. profile "
             "defaults to the deploy profile. Returns state (stopped, starting, running or failed), profile, address "
             "(the page's public address) and error.",
         .input_schema_json =
             R"json({"type":"object","properties":{"action":{"type":"string","enum":["share","stop","status"],"description":"Default share"},"profile":{"type":"string","description":"The web profile to share; default the deploy profile"},"wait_ms":{"type":"integer","minimum":1000,"maximum":120000}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& mcp = ctx.get_cached<mcp_manager>();
             std::string action = k_share_action;
             read_string(args, "action", action);
             if(action != k_share_action && action != k_stop_action && action != k_status_action)
             {
                 return {.text = "action is share, stop or status", .is_error = true};
             }
             const auto timeout = read_timeout_ms(args, k_default_share_timeout_ms, k_max_share_timeout_ms, "wait_ms");
             const auto deadline = std::chrono::steady_clock::now() + timeout;
             auto acted = mcp.invoke_on_main(
                 [&ctx, &args, &action]() -> tool_result
                 {
                     return run_public_link_action(ctx, args, action);
                 },
                 std::chrono::milliseconds(30000));
             if(!acted || acted->is_error)
             {
                 return acted ? *acted : tool_result{.text = "Timed out on the main thread", .is_error = true};
             }
             const auto read_status = [&mcp]()
             {
                 return mcp.invoke_on_main(
                     []()
                     {
                         return deployment::get_public_link_status();
                     });
             };
             auto status = read_status();
             while(action == k_share_action && status && status->state == deployment::public_link_state::starting &&
                   std::chrono::steady_clock::now() < deadline)
             {
                 std::this_thread::sleep_for(k_deploy_poll_interval);
                 status = read_status();
             }
             if(!status)
             {
                 return {.text = "Timed out reading the link on the main thread", .is_error = true};
             }
             return {.text = public_link_to_json(*status),
                     .is_error = status->state == deployment::public_link_state::failed};
         },
         .mutates_scene = false,
         .requires_main_thread = false,
         .effect = tool_effect::changes,
         .open_world = true,
         .former_arguments = {{"timeout_ms", "wait_ms"}}});

    registry.add(
        {.name = "deploy_android_device",
         .description =
             "Act on the game of the deploy profile (an Android profile) on a device without a new deploy, as the "
             "Deploy window's On Device row does. run_last_build installs <location>/<profile>/<project>.apk (from "
             "an earlier deploy_start of the profile) and starts it; its steps show in deploy_get_state and the game's log goes to the "
             "editor log as [Device] lines. follow_log follows the log of the game already running. clear_data "
             "removes the game's saved data (pm clear), which stops it. uninstall removes the game with its saved "
             "data. clear_data and uninstall finish in the background; logs_get_recent shows the outcome. "
             "android_device is an adb serial from deploy_get_state's android.devices; default the deploy "
             "settings' device, or the only ready one.",
         .input_schema_json =
             R"json({"type":"object","properties":{"action":{"type":"string","enum":["run_last_build","follow_log","clear_data","uninstall"]},"profile":{"type":"string","description":"An Android profile; default the deploy profile"},"android_device":{"type":"string","description":"adb serial; default the deploy settings' device, or the only ready one"}},"required":["action"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& mcp = ctx.get_cached<mcp_manager>();
             constexpr const char* actions[] = {"run_last_build", "follow_log", "clear_data", "uninstall"};
             std::string action;
             read_string(args, "action", action);
             if(std::find(std::begin(actions), std::end(actions), action) == std::end(actions))
             {
                 return {.text = fmt::format("action must be run_last_build, follow_log, clear_data or uninstall, not '{}'.", action),
                         .is_error = true};
             }
             std::string android_device;
             const bool has_device = read_string(args, "android_device", android_device);
             // The device check reads the last listing; this call may be the first of the session.
             if(has_device || !deployment::has_listed_android_devices())
             {
                 deployment::update_android_devices();
             }
             auto done = mcp.invoke_on_main(
                 [&ctx, &args, action, android_device, has_device]() -> tool_result
                 {
                     std::string error;
                     auto* pm = get_open_project(ctx, error);
                     auto* panel = get_deploy_panel(ctx);
                     if(pm == nullptr || panel == nullptr)
                     {
                         return {.text = pm == nullptr ? error : "Deploy window unavailable", .is_error = true};
                     }
                     std::string profile;
                     if(!read_target_profile(*pm, args, "profile", profile, error))
                     {
                         return {.text = error, .is_error = true};
                     }
                     auto params = *pm->get_profile_deploy_settings(profile);
                     if(params.deploy_target != deploy_platform::android)
                     {
                         return {.text = fmt::format("Profile {} is no Android profile. Pass profile, an Android one.", profile),
                                 .is_error = true};
                     }
                     if(has_device)
                     {
                         params.android_device = android_device;
                     }
                     const auto devices = deployment::get_android_devices();
                     // As in the Deploy window: the only ready device, or the named one by its own serial.
                     params.android_device = deployment::resolve_android_device(devices, params.android_device);
                     const auto ready_count = std::count_if(devices.begin(),
                                                            devices.end(),
                                                            [](const deployment::android_device& device)
                                                            {
                                                                return device.is_ready();
                                                            });
                     const bool is_ready = std::any_of(devices.begin(),
                                                       devices.end(),
                                                       [&params](const deployment::android_device& device)
                                                       {
                                                           return device.is_named(params.android_device) && device.is_ready();
                                                       });
                     if(!is_ready)
                     {
                         const auto text = params.android_device.empty()
                                               ? fmt::format("{} devices are ready. Pass android_device (deploy_get_state lists them).",
                                                             ready_count == 0 ? std::string("No") : std::to_string(ready_count))
                                               : fmt::format("'{}' is no connected, ready device. deploy_get_state lists them.",
                                                             params.android_device);
                         return {.text = text, .is_error = true};
                     }
                     if(panel->is_deploying() || deployment::is_android_device_busy())
                     {
                         return {.text = "A deploy or a device command is running; poll deploy_get_state", .is_error = true};
                     }
                     if(action == "run_last_build")
                     {
                         if(!deployment::has_android_package(ctx, params))
                         {
                             return {.text = fmt::format("No package at {}; run deploy_start of the profile first",
                                                         fs::to_utf8_string(deployment::get_android_package_path(ctx, params))),
                                     .is_error = true};
                         }
                         panel->run_last_android_build(ctx, params);
                         return {.text = fmt::format(R"({{"started":true,"steps":{}}})", panel->get_jobs().size()), .is_error = false};
                     }
                     if(action == "follow_log")
                     {
                         if(deployment::is_android_game_running())
                         {
                             return {.text = "The editor follows a game already; it ends with the game or Stop Game", .is_error = true};
                         }
                         deployment::follow_android_game(ctx, params);
                         return {.text = R"({"started":true})", .is_error = false};
                     }
                     if(action == "clear_data")
                     {
                         deployment::clear_android_game_data(ctx, params);
                         return {.text = R"({"started":true})", .is_error = false};
                     }
                     if(action == "uninstall")
                     {
                         deployment::uninstall_android_game(ctx, params);
                         return {.text = R"({"started":true})", .is_error = false};
                     }
                     return {.text = "Unknown action: " + action, .is_error = true};
                 },
                 std::chrono::milliseconds(30000));
             if(!done)
             {
                 return {.text = "Timed out on the main thread", .is_error = true};
             }
             return *done;
         },
         .mutates_scene = false,
         .requires_main_thread = false,
         .effect = tool_effect::destructive,
         .former_names = {"android_device_action"}});
}

} // namespace unravel::mcp
