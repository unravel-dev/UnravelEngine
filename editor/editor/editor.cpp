#include "editor.h"

#include <asset_compiler/asset_compiler.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/loading_screen.h>
#include <engine/rendering/renderer.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <packages/package_libraries.h>
#include <simulation/simulation.h>
#include <version/version.h>

#include <cstdint>
#include <string>

#include "assets/asset_watcher.h"
#include "audit/audit_manager.h"
#include "deploy/deploy_runtime.h"
#include "deploy/web_preview_server.h"
#include "deploy/web_public_link.h"
#include "editing/editing_manager.h"
#include "editing/picking_manager.h"
#include "editing/thumbnail_manager.h"
#include "events.h"
#include "hub/hub.h"
#include "imgui/imgui_interface.h"
#include "imgui/integration/imgui_notify.h"
#include "scripting/editor_script_system.h"
#include "system/mcp_manager.h"
#include "system/project_manager.h"
#include "system/project_thumbnail.h"
#include "system/sample_catalog_manager.h"
#include "system/sample_installer.h"
#include "system/version_manager.h"
#include "navigation/nav_bake_service.h"
#include "navigation/nav_overlay.h"
#include "navigation/nav_probe.h"
#include "terrain/terrain_bake_service.h"
#include "foliage/foliage_impostor_baker.h"
#include "terrain/terrain_brush.h"
#include "foliage/foliage_brush.h"
#include <filedialog/filedialog.h>


namespace unravel
{
namespace
{
/// The toast about a runtime that deploys cannot ship stays until it is dismissed (an hour at most); the
/// deploy panel keeps listing the problem either way.
constexpr int RUNTIME_PROBLEM_TOAST_DURATION_MS = 60 * 60 * 1000;

/// Tells the user when the editor runs on a .NET runtime a deploy cannot ship: scripts work, but deploys
/// stay blocked until the preferred runtime is installed.
void warn_about_runtime_problem()
{
    const auto problem = deployment::get_runtime_problem();
    if(problem.empty())
    {
        return;
    }
    APPLOG_WARNING("{}", problem);
    ImGuiToast toast(ImGuiToastType_Warning, RUNTIME_PROBLEM_TOAST_DURATION_MS, "%s", problem.c_str());
    toast.set_show_dismiss_button(true);
    ImGui::PushNotification(toast);
}
} // namespace

REFLECTION_REGISTRATION
{
    entt::meta_factory<editor>{}
        .type("editor"_hs)
        .func<&editor::create>("create"_hs)
        .func<&editor::init>("init"_hs)
        .func<&editor::deinit>("deinit"_hs)
        .func<&editor::destroy>("destroy"_hs)
        .func<&editor::process>("process"_hs)
        .func<&editor::interrupt>("interrupt"_hs)
        .func<&editor::prepare_restart>("prepare_restart"_hs);


}

auto editor::create(rtti::context& ctx, cmd_line::parser& parser) -> bool
{
    if(!engine::create(ctx, parser))
    {
        return false;
    }
    // A development tool: its log stays beside it. Printing the help keeps the log of the last session.
    if(!parser.is_help_requested())
    {
        engine::open_log(fs::resolve_protocol("binary:/"));
    }

    // The engine's first script build runs while its systems initialize.
    script_system::set_library_builder(&packages::build_script_library);
    asset_compiler::register_editor_script_libraries();

    fs::path binary_path = fs::resolve_protocol("binary:/");
    fs::path editor_data = binary_path / "data" / "editor";
    fs::add_path_protocol("editor", editor_data);

    ctx.add<ui_events>();
    ctx.add<project_manager>(ctx, parser);
    ctx.add<imgui_interface>(ctx);
    ctx.add<hub>(ctx);
    ctx.add<editing_manager>();
    ctx.add<editor_script_system>();
    ctx.add<picking_manager>();
    ctx.add<terrain_bake_service>();
    ctx.add<nav_bake_service>();
    ctx.add<nav_overlay>();
    ctx.add<nav_probe>();
    ctx.add<foliage_impostor_baker>();
    ctx.add<terrain_brush_service>();
    ctx.add<foliage_brush_service>();
    ctx.add<thumbnail_manager>();
    ctx.add<project_thumbnail>();
    ctx.add<asset_watcher>();
    ctx.add<version_manager>();
    ctx.add<sample_catalog_manager>();
    ctx.add<sample_installer>();
    ctx.add<audit_manager>(parser);
    ctx.add<mcp_manager>(parser);

    return true;
}

auto editor::init(const cmd_line::parser& parser) -> bool
{
    auto& ctx = engine::context();
    auto& ls = ctx.get_cached<loading_screen>();
    ls.begin_session("Starting the editor");

    // Until the editor UI is up, a failure shows in a message box of the system, as text.
    ls.set_on_fail([](const std::string& module, const loading_screen::failure& reason) -> void
    {
        native::message_box(to_text(reason),
                            native::dialog_type::ok,
                            native::icon_type::error,
                            reason.title.empty() ? module : reason.title);
    });

    // Peek project boot settings (if -p/--project) before cold system init.
    ctx.get_cached<project_manager>().prepare_boot_config(ctx, parser);

    // --- Phase 1: core systems (no ImGui yet, console-only progress) ---

    if(!engine::init_core(parser,
                          [&ctx, &parser]() -> bool
                          {
                              return create_main_window(ctx, parser);
                          }))
    {
        return false;
    }

    ls.begin_module("Window");
    if(!ls.check(show_main_window(ctx)))
    {
        return false;
    }

    // {
    //     auto& rend = ctx.get_cached<renderer>();
    //     rend.set_vsync(false);

    //     auto& sim = ctx.get_cached<simulation>();
    //     auto primary_display = os::display::get_primary_display_index();
    //     auto desktop_mode = os::display::get_desktop_mode(primary_display);
    //     sim.set_max_fps(desktop_mode.refresh_rate > 0 ? desktop_mode.refresh_rate : 144);            // uncapped while focused (active)
    //     sim.set_max_inactive_fps(30);  // throttled while unfocused
    // }

    ls.begin_module("Editor UI");
    if(!ls.check(ctx.get_cached<imgui_interface>().init_basic(ctx)))
    {
        return false;
    }

    // --- ImGui is now available: register the visual loading screen ---

    auto& imgui = ctx.get_cached<imgui_interface>();
    ls.set_visualizer([&imgui, &ctx](const loading_screen& screen) -> void
    {
        imgui.render_loading_frame(ctx, screen);
    });
    // From here a failure shows on a page of the editor, whose commands copy with a click.
    ls.set_on_fail([&imgui, &ctx](const std::string& module, const loading_screen::failure& reason) -> void
    {
        imgui.show_failure_page(ctx, module, reason);
    });


    // --- Phase 2: engine assets (visual progress bar) ---

    ls.begin_module("Asset Watcher");
    auto& aw = ctx.get_cached<asset_watcher>();
    if(!ls.check(aw.init(ctx)))
    {
        return false;
    }
    ls.begin_module("Engine Assets");
    aw.watch_assets(ctx, "engine:/", true, [&ls](size_t completed, size_t total, const std::string& step, const std::string& item) -> void
    {
        ls.progress(completed, total, step, item);
    });


    // --- Phase 3: engine subsystems (visual module names) ---

    if(!engine::init_systems(parser))
    {
        return false;
    }

    // --- Phase 4: editor assets (visual progress bar) ---

    ls.begin_module("Editor Assets");
    aw.watch_assets(ctx, "editor:/", true, [&ls](size_t completed, size_t total, const std::string& step, const std::string& item) -> void
    {
        ls.progress(completed, total, step, item);
    });

    // --- Phase 5: editor subsystems ---

    ls.begin_module("Editor UI Finalize");
    if(!ls.check(ctx.get_cached<imgui_interface>().init_finalize(ctx)))
    {
        return false;
    }

    ls.begin_module("Hub");
    if(!ls.check(ctx.get_cached<hub>().init(ctx)))
    {
        return false;
    }

    ls.begin_module("Editing");
    if(!ls.check(ctx.get_cached<editing_manager>().init(ctx)))
    {
        return false;
    }

    ls.begin_module("Picking");
    if(!ls.check(ctx.get_cached<picking_manager>().init(ctx)))
    {
        return false;
    }

    ls.begin_module("Terrain");
    if(!ls.check(ctx.get_cached<terrain_bake_service>().init(ctx)))
    {
        return false;
    }
    ls.begin_module("Navigation");
    if(!ls.check(ctx.get_cached<nav_bake_service>().init(ctx)))
    {
        return false;
    }
    if(!ls.check(ctx.get_cached<nav_overlay>().init(ctx)))
    {
        return false;
    }
    if(!ls.check(ctx.get_cached<nav_probe>().init(ctx)))
    {
        return false;
    }
    if(!ls.check(ctx.get_cached<foliage_impostor_baker>().init(ctx)))
    {
        return false;
    }
    if(!ls.check(ctx.get_cached<terrain_brush_service>().init(ctx)))
    {
        return false;
    }
    if(!ls.check(ctx.get_cached<foliage_brush_service>().init(ctx)))
    {
        return false;
    }

    ls.begin_module("Thumbnails");
    if(!ls.check(ctx.get_cached<thumbnail_manager>().init(ctx)))
    {
        return false;
    }
    if(!ls.check(ctx.get_cached<project_thumbnail>().init(ctx)))
    {
        return false;
    }

    // Before a project opens: it loads the project's editor scripts when the project's scripts load.
    ls.begin_module("Editor Scripts");
    if(!ls.check(ctx.get_cached<editor_script_system>().init(ctx)))
    {
        return false;
    }

    ls.begin_module("Project Manager");
    if(!ls.check(ctx.get_cached<project_manager>().init(ctx, parser)))
    {
        return false;
    }

    ls.begin_module("Version Manager");
    if(!ls.check(ctx.get_cached<version_manager>().init(ctx)))
    {
        return false;
    }

    ls.begin_module("Sample Catalog");
    if(!ls.check(ctx.get_cached<sample_catalog_manager>().init(ctx)))
    {
        return false;
    }

    ls.begin_module("Project Audit");
    if(!ls.check(ctx.get_cached<audit_manager>().init(ctx, parser)))
    {
        return false;
    }

    ls.begin_module("MCP Server");
    if(!ls.check(ctx.get_cached<mcp_manager>().init(ctx, parser)))
    {
        return false;
    }

    ls.end_session();
    warn_about_runtime_problem();
    return true;
}

auto editor::create_main_window(rtti::context& ctx, const cmd_line::parser& parser) -> bool
{
    // The backend is not up yet; show_main_window adds its name to the title.
    const std::string title = "Unravel Editor";
    auto& rend = ctx.get_cached<renderer>();
    std::string window_geometry;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool maximized = false;
    if(parser.try_get("window", window_geometry) &&
       renderer::parse_window_geometry(window_geometry, x, y, width, height, maximized))
    {
        uint32_t flags = os::window::resizable;
        if(maximized)
        {
            flags |= os::window::maximized;
        }
        rend.create_window(title, x, y, width, height, flags);
        return true;
    }
    const uint32_t flags = os::window::resizable | os::window::maximized;
    const auto primary_display = os::display::get_primary_display_index();
    rend.create_window_for_display(primary_display, title, flags);
    return true;
}

auto editor::show_main_window(rtti::context& ctx) -> bool
{
    auto* main_window = ctx.get_cached<renderer>().get_main_window();
    if(!main_window)
    {
        return false;
    }
    auto& window = main_window->get_window();
    window.set_title(
        fmt::format("Unravel Editor <{}> {}", bgfx::getRendererName(bgfx::getRendererType()), version::get_full()));
    window.show();
    return true;
}

auto editor::deinit() -> bool
{
    auto& ctx = engine::context();

    deployment::stop_public_link();
    deployment::get_web_preview_server().stop();

    if(!ctx.get_cached<mcp_manager>().deinit(ctx))
    {
        return false;
    }

    if(!ctx.get_cached<project_thumbnail>().deinit(ctx))
    {
        return false;
    }

    if(!ctx.get_cached<thumbnail_manager>().deinit(ctx))
    {
        return false;
    }

    if(!ctx.get_cached<foliage_brush_service>().deinit(ctx))
    {
        return false;
    }
    if(!ctx.get_cached<terrain_brush_service>().deinit(ctx))
    {
        return false;
    }
    if(!ctx.get_cached<foliage_impostor_baker>().deinit(ctx))
    {
        return false;
    }
    if(!ctx.get_cached<nav_probe>().deinit(ctx))
    {
        return false;
    }
    if(!ctx.get_cached<nav_overlay>().deinit(ctx))
    {
        return false;
    }
    if(!ctx.get_cached<nav_bake_service>().deinit(ctx))
    {
        return false;
    }
    if(!ctx.get_cached<terrain_bake_service>().deinit(ctx))
    {
        return false;
    }

    if(!ctx.get_cached<picking_manager>().deinit(ctx))
    {
        return false;
    }

    if(!ctx.get_cached<editing_manager>().deinit(ctx))
    {
        return false;
    }

    if(!ctx.get_cached<hub>().deinit(ctx))
    {
        return false;
    }

    if(!ctx.get_cached<imgui_interface>().deinit(ctx))
    {
        return false;
    }

    
    if(!ctx.get_cached<asset_watcher>().deinit(ctx))
    {
        return false;
    }

    // Before the project closes: its editor scripts unload before the project's scripts.
    if(!ctx.get_cached<editor_script_system>().deinit(ctx))
    {
        return false;
    }

    if(!ctx.get_cached<project_manager>().deinit(ctx))
    {
        return false;
    }

    if(!ctx.get_cached<version_manager>().deinit(ctx))
    {
        return false;
    }

    if(!ctx.get_cached<sample_catalog_manager>().deinit(ctx))
    {
        return false;
    }

    if(!ctx.get_cached<sample_installer>().deinit(ctx))
    {
        return false;
    }

    if(!ctx.get_cached<audit_manager>().deinit(ctx))
    {
        return false;
    }

    {
        auto& aw = ctx.get_cached<asset_watcher>();
        aw.unwatch_assets(ctx, "editor:/");
        aw.unwatch_assets(ctx, "engine:/");
    }

    return engine::deinit();
}

auto editor::destroy() -> bool
{
    auto& ctx = engine::context();

    ctx.remove<asset_watcher>();
    ctx.remove<project_thumbnail>();
    ctx.remove<thumbnail_manager>();
    ctx.remove<foliage_brush_service>();
    ctx.remove<terrain_brush_service>();
    ctx.remove<foliage_impostor_baker>();
    ctx.remove<nav_probe>();
    ctx.remove<nav_overlay>();
    ctx.remove<nav_bake_service>();
    ctx.remove<terrain_bake_service>();
    ctx.remove<picking_manager>();
    ctx.remove<editor_script_system>();
    ctx.remove<editing_manager>();

    ctx.remove<hub>();
    ctx.remove<imgui_interface>();

    ctx.remove<project_manager>();
    ctx.remove<sample_installer>();
    ctx.remove<sample_catalog_manager>();
    ctx.remove<audit_manager>();
    ctx.remove<version_manager>();
    ctx.remove<mcp_manager>();

    ctx.remove<ui_events>();

    return engine::destroy();
}

auto editor::process() -> int
{
    return engine::process();
}
auto editor::interrupt() -> bool
{
    return engine::interrupt();
}

void editor::prepare_restart(std::vector<std::string>& arguments)
{
    auto& ctx = engine::context();
    auto& pm = ctx.get_cached<project_manager>();
    pm.prepare_restart(arguments);
    auto& rend = ctx.get_cached<renderer>();
    rend.prepare_restart(arguments);
}

} // namespace unravel
