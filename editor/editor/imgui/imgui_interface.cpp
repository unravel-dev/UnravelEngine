#include "imgui_interface.h"
#include "failure_page.h"
#include "imgui/imgui.h"
#include "integration/imgui_style.h"
#include "loading_page.h"
#include <editor/events.h>
#include <editor/system/project_manager.h>
#include <engine/profiler/profiler.h>

#include <engine/events.h>
#include <engine/loading_screen.h>
#include <engine/rendering/renderer.h>
#include <graphics/graphics.h>

#include <logging/logging.h>

#include <string>
#include <thread>

namespace unravel
{
namespace
{
/// The pause between the frames of the failure page: it waits on the user and changes only when they act.
constexpr auto FAILURE_PAGE_FRAME_PAUSE = std::chrono::milliseconds(15);

/// Whether an event asks the application to end: the system's quit or the close button of a window.
auto is_quit_request(const os::event& e) -> bool
{
    return e.type == os::events::quit || (e.type == os::events::window && e.window.type == os::window_event_id::close);
}
} // namespace

imgui_interface::imgui_interface(rtti::context& ctx)
{
    auto& ev = ctx.get_cached<events>();

    ev.on_os_event.connect(sentinel_, 1000, this, &imgui_interface::on_os_event);
    ev.on_frame_render.connect(sentinel_, -100000, this, &imgui_interface::on_frame_ui_render);
}

imgui_interface::~imgui_interface()
{
    if(inited_)
    {
        imguiDestroy();
    }
}

auto imgui_interface::init_basic(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    const auto& rend = ctx.get_cached<renderer>();
    const auto& main_window = rend.get_main_window();
    imguiCreate(main_window, 14.0f);

    const auto& settings = ctx.get_cached<project_manager>().get_editor_settings();
    imgui_style::set_theme(imgui_style::find_theme(settings.appearance.theme));

    inited_ = true;
    return true;
}

auto imgui_interface::init_finalize(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    imguiCreateCubemapProgram();
    return true;
}

auto imgui_interface::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    loading_page_.release();

    return true;
}

void imgui_interface::render_loading_frame(rtti::context& ctx, const loading_screen& screen)
{
    auto now = std::chrono::steady_clock::now();
    auto dt = now - last_frame_time_;

    if(dt < std::chrono::milliseconds(32) && screen.completed() != screen.total())
    {
        return;
    }

    last_frame_time_ = now;

    auto& rend = ctx.get_cached<renderer>();
    auto window = rend.get_main_window();
    if(!window)
    {
        return;
    }

    os::event e{};
    while(os::poll_event(e))
    {
        imguiProcessEvent(e);
    }

    present_screen(ctx,
                   [this, &ctx, &screen]()
                   {
                       loading_page_.draw(ctx, screen);
                   });
}

void imgui_interface::show_failure_page(rtti::context& ctx,
                                        const std::string& module,
                                        const loading_screen::failure& reason)
{
    if(!ctx.get_cached<renderer>().get_main_window())
    {
        return;
    }
    failure_page page(module, reason);
    while(!page.is_closed())
    {
        os::event e{};
        while(os::poll_event(e))
        {
            if(is_quit_request(e))
            {
                page.close();
            }
            imguiProcessEvent(e);
        }
        present_screen(ctx,
                       [&page]()
                       {
                           page.draw();
                       });
        std::this_thread::sleep_for(FAILURE_PAGE_FRAME_PAUSE);
    }
}

void imgui_interface::present_screen(rtti::context& ctx, const std::function<void()>& draw_page)
{
    auto& rend = ctx.get_cached<renderer>();
    auto window = rend.get_main_window();
    if(!window)
    {
        return;
    }

    // The events a page pumps never reach the renderer, so a resize while it shows is picked up here.
    rend.sync_main_surface();
    auto& present_pass = window->begin_present_pass();
    present_pass.clear();

    imguiBeginFrame(1.0f / 60.0f);
    draw_page();

    auto& main_surface = window->get_surface();
    gfx::render_pass pass("ImGui/Loading Pass");
    pass.bind(main_surface.get());
    imguiEndFrame(pass.id);

    gfx::render_pass end_pass(gfx::render_pass::get_max_pass_id(), "Backbuffer/Loading Present");
    end_pass.bind();
    gfx::frame();

    gfx::render_pass::reset();
}

void imgui_interface::on_os_event(rtti::context& ctx, os::event& e)
{
    imguiProcessEvent(e);
}

void imgui_interface::on_frame_ui_render(rtti::context& ctx, const frame_times& times)
{
    const auto& ev = ctx.get_cached<ui_events>();

    const auto& rend = ctx.get_cached<renderer>();
    const auto& main_window = rend.get_main_window();
    const auto& main_surface = main_window->get_surface();

    APP_SCOPE_PERF("ImGui Frame");
    // The editor UI and its frame statistics run on real time, not on the game's scaled and
    // pausable clock.
    imguiBeginFrame(times.real.count());

    ev.on_frame_ui_render(ctx, times);

    gfx::render_pass pass("ImGui/Pass");
    pass.bind(main_surface.get());
    // The first pass on the main window this frame (the renderer leaves the clear to it).
    pass.clear();
    imguiEndFrame(pass.id);
}

} // namespace unravel
