#include "editor_windows.h"
#include "editor_script_system.h"

#include <editor/editing/editing_manager.h>
#include <editor/editing/script_commands.h>
#include <editor/hub/panels/dockspace.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspector.h>
#include <editor/imgui/integration/imgui.h>
#include <editor/imgui/integration/imgui_style.h>
#include <editor/system/project_manager.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/meta/ecs/components/script_component.hpp>
#include <engine/scripting/ecs/systems/bindings/script_glue_common.h>
#include <engine/scripting/ecs/systems/script_interop.h>
#include <engine/scripting/ecs/systems/script_system.h>

#include <imgui/imgui_internal.h>
#include <logging/logging.h>

namespace unravel
{
namespace editor_windows_detail
{

/// The window host the internal calls act on; null while the editor's script system is not there.
auto get_window_host() -> editor_window_host*
{
    auto& ctx = engine::context();
    if(!ctx.has<editor_script_system>())
    {
        return nullptr;
    }
    return &ctx.get_cached<editor_script_system>().get_editor_windows();
}

/// The selected entities of the scene editor scripts reach, as the last count call listed them.
auto get_listed_selection() -> std::vector<entt::entity>&
{
    static std::vector<entt::entity> listed;
    return listed;
}

/// Whether @p entity is an entity of the scene editor scripts reach.
auto is_in_window_scene(rtti::context& ctx, const entt::handle& entity) -> bool
{
    auto* scn = script_commands::get_scene(ctx);
    return scn != nullptr && entity.valid() && entity.registry() == scn->registry.get();
}

/// @p text with a period at its end, unless it ends a sentence already.
auto end_window_sentence(std::string text) -> std::string
{
    if(text.empty() || (text.back() != '.' && text.back() != '!' && text.back() != '?'))
    {
        text += '.';
    }
    return text;
}

/// The ImGui name of a window titled @p title: the whole title shown, the window known by its type @p type_name so
/// its dock place stays when the title changes. ImGui ends a name's shown text at "##", so a '#' after another is
/// set apart by a space.
auto get_window_label(const std::string& title, const std::string& type_name) -> std::string
{
    std::string label;
    label.reserve(title.size() + type_name.size() + 4);
    for(const char c : title)
    {
        if(c == '#' && !label.empty() && label.back() == '#')
        {
            label += ' ';
        }
        label += c;
    }
    return label + "###" + type_name;
}

// The internal calls of Unravel.EditorTools.WindowInternal.

auto internal_m2n_open_window(const dotnet::type& type, const std::string& title) -> dotnet::object
{
    auto* host = get_window_host();
    return host == nullptr ? dotnet::object{} : host->open(engine::context(), type, title);
}

void internal_m2n_close_window(const dotnet::type& type)
{
    if(auto* host = get_window_host())
    {
        host->close(engine::context(), type.get_fullname());
    }
}

void internal_m2n_focus_window(const dotnet::type& type)
{
    if(auto* host = get_window_host())
    {
        host->focus(type.get_fullname());
    }
}

auto internal_m2n_get_window_title(const dotnet::type& type) -> std::string
{
    auto* host = get_window_host();
    return host == nullptr ? std::string{} : host->get_title(type.get_fullname());
}

void internal_m2n_set_window_title(const dotnet::type& type, const std::string& title)
{
    if(auto* host = get_window_host())
    {
        host->set_title(engine::context(), type.get_fullname(), title);
    }
}

auto internal_m2n_window_has_focus(const dotnet::type& type) -> bool
{
    auto* host = get_window_host();
    return host != nullptr && host->has_focus(type.get_fullname());
}

// The internal calls of Unravel.EditorTools.Selection.

auto internal_m2n_get_active_selected_entity() -> entt::entity
{
    auto& ctx = engine::context();
    if(!ctx.has<editing_manager>())
    {
        return entt::entity(0);
    }
    const auto* active = ctx.get_cached<editing_manager>().try_get_active_selection_as<entt::handle>();
    return active != nullptr && is_in_window_scene(ctx, *active) ? to_script_entity(*active) : entt::entity(0);
}

auto internal_m2n_get_selected_entity_count() -> int
{
    auto& ctx = engine::context();
    auto& listed = get_listed_selection();
    listed.clear();
    if(!ctx.has<editing_manager>())
    {
        return 0;
    }
    for(const auto& entity : ctx.get_cached<editing_manager>().try_get_selections_as_copy<entt::handle>())
    {
        if(is_in_window_scene(ctx, entity))
        {
            listed.push_back(entity.entity());
        }
    }
    return static_cast<int>(listed.size());
}

auto internal_m2n_get_selected_entity(int index) -> entt::entity
{
    const auto& listed = get_listed_selection();
    return index >= 0 && index < static_cast<int>(listed.size()) ? listed[index] : entt::entity(0);
}

} // namespace editor_windows_detail

struct editor_window_host::invokers
{
    dotnet::type window_type;
    dotnet::method_invoker<dotnet::object(dotnet::type)> make;
    dotnet::method_invoker<void(dotnet::object)> enable;
    dotnet::method_invoker<void(dotnet::object)> disable;
    dotnet::method_invoker<void(dotnet::object)> draw;
};

editor_window_host::editor_window_host() = default;
editor_window_host::~editor_window_host() = default;

void editor_window_host::register_internal_calls()
{
    namespace detail = editor_windows_detail;
    auto windows = dotnet::internal_call_registry("Unravel.EditorTools.WindowInternal");
    windows.add_internal_call("internal_m2n_open_window", script_internal_call(detail::internal_m2n_open_window));
    windows.add_internal_call("internal_m2n_close_window", script_internal_call(detail::internal_m2n_close_window));
    windows.add_internal_call("internal_m2n_focus_window", script_internal_call(detail::internal_m2n_focus_window));
    windows.add_internal_call("internal_m2n_get_window_title",
                              script_internal_call(detail::internal_m2n_get_window_title));
    windows.add_internal_call("internal_m2n_set_window_title",
                              script_internal_call(detail::internal_m2n_set_window_title));
    windows.add_internal_call("internal_m2n_window_has_focus",
                              script_internal_call(detail::internal_m2n_window_has_focus));

    auto selection = dotnet::internal_call_registry("Unravel.EditorTools.Selection");
    selection.add_internal_call("internal_m2n_get_active_selected_entity",
                                script_internal_call(detail::internal_m2n_get_active_selected_entity));
    selection.add_internal_call("internal_m2n_get_selected_entity_count",
                                script_internal_call(detail::internal_m2n_get_selected_entity_count));
    selection.add_internal_call("internal_m2n_get_selected_entity",
                                script_internal_call(detail::internal_m2n_get_selected_entity));
}

void editor_window_host::on_api_loaded(const dotnet::assembly& api)
{
    invokers_.reset();
    try
    {
        auto host = api.get_type("Unravel.EditorTools", "WindowHost");
        auto window_type = api.get_type("Unravel.EditorTools", "EditorWindow");
        if(!host.valid() || !window_type.valid())
        {
            APPLOG_ERROR("The editor's script library has no WindowHost or EditorWindow type, so editor windows do "
                         "not open.");
            return;
        }
        auto loaded = std::make_unique<invokers>();
        loaded->window_type = window_type;
        loaded->make = dotnet::make_method_invoker<dotnet::object(dotnet::type)>(host.get_method("internal_n2m_make", 1));
        loaded->enable =
            dotnet::make_method_invoker<void(dotnet::object)>(host.get_method("internal_n2m_enable", 1));
        loaded->disable =
            dotnet::make_method_invoker<void(dotnet::object)>(host.get_method("internal_n2m_disable", 1));
        loaded->draw = dotnet::make_method_invoker<void(dotnet::object)>(host.get_method("internal_n2m_draw", 1));
        invokers_ = std::move(loaded);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
    }
}

void editor_window_host::on_api_unloading()
{
    // The windows hold types of the library: their objects go with it. The owner drops them first, which keeps
    // their fields; this only lets go of any it did not.
    for(auto& [name, entry] : windows_)
    {
        entry.object.reset();
        entry.has_focus = false;
    }
    invokers_.reset();
    libraries_.clear();
}

void editor_window_host::set_libraries(std::vector<dotnet::assembly> libraries)
{
    libraries_ = std::move(libraries);
}

void editor_window_host::open_project(rtti::context& ctx, bool are_libraries_settled)
{
    drop_windows(ctx);
    windows_.clear();
    reported_missing_.clear();
    auto& pm = ctx.get_cached<project_manager>();
    if(!pm.has_open_project())
    {
        return;
    }
    for(const auto& kept : pm.get_project_editor_settings().script_windows)
    {
        if(!kept.type_name.empty())
        {
            windows_[kept.type_name].state = kept;
        }
    }
    make_windows(ctx, are_libraries_settled);
}

void editor_window_host::close_project(rtti::context& ctx)
{
    drop_windows(ctx);
    store(ctx, false);
    windows_.clear();
    reported_missing_.clear();
}

void editor_window_host::make_windows(rtti::context& ctx, bool are_libraries_settled)
{
    if(!invokers_ || is_dropping_)
    {
        return;
    }
    bool closed_any = false;
    for(auto& [name, entry] : windows_)
    {
        if(!entry.state.is_open || entry.object)
        {
            continue;
        }
        const auto type = find_type(name);
        if(!type.valid())
        {
            if(are_libraries_settled)
            {
                entry.state.is_open = false;
                closed_any = true;
                if(reported_missing_.insert(name).second)
                {
                    APPLOG_WARNING("The editor window {} closed: no editor script defines it now. Its values are "
                                   "kept for when the type returns.",
                                   name);
                }
            }
            continue;
        }
        if(!make(ctx, entry, type))
        {
            entry.state.is_open = false;
            closed_any = true;
        }
    }
    if(closed_any)
    {
        store(ctx, false);
    }
}

void editor_window_host::drop_windows(rtti::context& ctx)
{
    is_dropping_ = true;
    for(auto& [name, entry] : windows_)
    {
        drop(ctx, entry);
    }
    is_dropping_ = false;
}

auto editor_window_host::open(rtti::context& ctx, const dotnet::type& type, const std::string& title) -> dotnet::object
{
    if(is_dropping_ || !is_window_type(type))
    {
        return {};
    }
    auto& entry = get_entry(type);
    if(entry.is_dropping)
    {
        return {};
    }
    if(!title.empty())
    {
        entry.state.title = title;
    }
    entry.wants_focus = true;
    entry.wants_close = false;
    if(!entry.object)
    {
        entry.state.is_open = true;
        entry.failure.reset();
        if(!make(ctx, entry, type))
        {
            entry.state.is_open = false;
        }
        store(ctx, true);
    }
    return entry.object ? entry.object->get_object() : dotnet::object{};
}

void editor_window_host::close(rtti::context& ctx, const std::string& type_name)
{
    const auto found = windows_.find(type_name);
    if(found == windows_.end() || !found->second.state.is_open)
    {
        return;
    }
    auto& entry = found->second;
    if(entry.is_dropping)
    {
        // Its OnDisable asked while the windows drop for a reload or a project close: the drop under way keeps its
        // fields, and it is not made again.
        entry.state.is_open = false;
        entry.wants_close = false;
        store(ctx, false);
        return;
    }
    if(is_drawing_)
    {
        entry.wants_close = true;
        return;
    }
    close_now(ctx, entry);
}

void editor_window_host::focus(const std::string& type_name)
{
    const auto found = windows_.find(type_name);
    if(found != windows_.end())
    {
        found->second.wants_focus = true;
    }
}

auto editor_window_host::get_title(const std::string& type_name) const -> std::string
{
    const auto found = windows_.find(type_name);
    return found == windows_.end() ? std::string{} : found->second.state.title;
}

void editor_window_host::set_title(rtti::context& ctx, const std::string& type_name, const std::string& title)
{
    const auto found = windows_.find(type_name);
    if(found == windows_.end() || found->second.state.title == title)
    {
        return;
    }
    found->second.state.title = title;
    store(ctx, false);
}

auto editor_window_host::has_focus(const std::string& type_name) const -> bool
{
    const auto found = windows_.find(type_name);
    return found != windows_.end() && found->second.has_focus;
}

auto editor_window_host::list_windows() const -> std::vector<window_info>
{
    std::vector<window_info> listed;
    std::set<std::string> seen;
    for(auto library = libraries_.rbegin(); invokers_ && library != libraries_.rend(); ++library)
    {
        if(!library->valid())
        {
            continue;
        }
        try
        {
            for(const auto& type : library->get_types_derived_from(invokers_->window_type))
            {
                auto name = type.get_fullname();
                if(type.is_abstract() || !seen.insert(name).second)
                {
                    continue;
                }
                window_info info;
                const auto found = windows_.find(name);
                const bool is_kept = found != windows_.end();
                info.title = is_kept && !found->second.state.title.empty() ? found->second.state.title : type.get_name();
                info.is_open = is_kept && found->second.state.is_open;
                info.type_name = std::move(name);
                listed.push_back(std::move(info));
            }
        }
        catch(const dotnet::exception& e)
        {
            script_system::log_exception(e);
        }
    }
    for(const auto& [name, entry] : windows_)
    {
        if(seen.count(name) == 0)
        {
            listed.push_back({name, entry.state.title, entry.state.is_open, true});
        }
    }
    return listed;
}

auto editor_window_host::record_layout(rtti::context& ctx,
                                       custom_editor_host& custom_editors,
                                       const std::string& type_name,
                                       custom_editor_layout& layout,
                                       const std::function<void(const dotnet::object&)>& visit,
                                       std::string& error) -> bool
{
    const auto type = find_type(type_name);
    if(!type.valid())
    {
        error = fmt::format("No loaded editor script defines a window named {}: window_list lists the windows.",
                            type_name);
        return false;
    }
    const auto found = windows_.find(type_name);
    if(found != windows_.end() && found->second.state.is_open && found->second.object)
    {
        auto& entry = found->second;
        // Kept alive by this call should a click close the window.
        const auto pinned = entry.object;
        const auto object = pinned->get_object();
        const editor_window_request request{type_name, pinned, script_commands::get_scene(ctx)};
        // A Close() the click asks for waits until the code returns, as it does during a draw.
        const bool was_drawing = std::exchange(is_drawing_, true);
        custom_editors.record_window_layout(ctx,
                                            request,
                                            [&]()
                                            {
                                                invokers_->draw(object);
                                            },
                                            layout);
        is_drawing_ = was_drawing;
        visit(object);
        if(!was_drawing && entry.wants_close)
        {
            close_now(ctx, entry);
        }
        else if(layout.pressed)
        {
            store(ctx, true);
        }
        return true;
    }

    dotnet::object_pinned_ptr pinned;
    try
    {
        const std::string fields = found != windows_.end() ? found->second.state.fields : std::string{};
        pinned = dotnet::make_object_pinned(make_object(ctx, type, fields));
        const auto made = pinned->get_object();
        run_in_window_scene(ctx,
                            [&]()
                            {
                                invokers_->enable(made);
                            });
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
        error = fmt::format("The window {} could not be read: making it or its OnEnable threw, as the log says.",
                            type_name);
        return false;
    }
    const auto object = pinned->get_object();
    const editor_window_request request{type_name, pinned, script_commands::get_scene(ctx)};
    custom_editors.record_window_layout(ctx,
                                        request,
                                        [&]()
                                        {
                                            invokers_->draw(object);
                                        },
                                        layout);
    visit(object);
    try
    {
        run_in_window_scene(ctx,
                            [&]()
                            {
                                invokers_->disable(object);
                            });
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
    }
    if(layout.pressed)
    {
        std::string saved;
        run_in_window_scene(ctx,
                            [&]()
                            {
                                saved = save_members_to_string(object);
                            });
        if(!saved.empty())
        {
            get_entry(type).state.fields = std::move(saved);
            store(ctx, true);
        }
    }
    return true;
}

auto editor_window_host::write_fields(rtti::context& ctx,
                                      const std::string& type_name,
                                      const std::function<bool(dotnet::object&)>& write,
                                      std::string& error) -> bool
{
    const auto type = find_type(type_name);
    if(!type.valid())
    {
        error = fmt::format("No loaded editor script defines a window named {}: window_list lists the windows.",
                            type_name);
        return false;
    }
    const auto found = windows_.find(type_name);
    const bool is_live = found != windows_.end() && found->second.state.is_open && found->second.object;
    // The writes go to a copy first, so a refused one leaves the window as it was.
    std::string fields = found != windows_.end() ? found->second.state.fields : std::string{};
    if(is_live)
    {
        run_in_window_scene(ctx,
                            [&]()
                            {
                                fields = save_members_to_string(found->second.object->get_object());
                            });
    }
    dotnet::object_pinned_ptr pinned;
    try
    {
        pinned = dotnet::make_object_pinned(make_object(ctx, type, fields));
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
        error = fmt::format("The window {} could not be made to hold its fields: making it threw, as the log says.",
                            type_name);
        return false;
    }
    auto object = pinned->get_object();
    bool is_written = false;
    std::string saved;
    run_in_window_scene(ctx,
                        [&]()
                        {
                            is_written = write(object);
                            if(is_written)
                            {
                                saved = save_members_to_string(object);
                            }
                        });
    if(saved.empty())
    {
        return true;
    }
    // A setter the write ran may have closed the window: then its kept fields take the values.
    if(is_live && found->second.object)
    {
        auto live = found->second.object->get_object();
        run_in_window_scene(ctx,
                            [&]()
                            {
                                load_members_from_string(saved, live);
                            });
    }
    else
    {
        get_entry(type).state.fields = std::move(saved);
    }
    store(ctx, true);
    return true;
}

void editor_window_host::draw(rtti::context& ctx, custom_editor_host& custom_editors)
{
    if(windows_.empty())
    {
        return;
    }
    is_drawing_ = true;
    for(auto& [name, entry] : windows_)
    {
        if(entry.state.is_open)
        {
            draw_window(ctx, custom_editors, entry);
        }
    }
    is_drawing_ = false;
    for(auto& [name, entry] : windows_)
    {
        if(entry.wants_close)
        {
            close_now(ctx, entry);
        }
    }
}

auto editor_window_host::find_type(const std::string& type_name) const -> dotnet::type
{
    for(auto library = libraries_.rbegin(); library != libraries_.rend(); ++library)
    {
        if(!library->valid())
        {
            continue;
        }
        try
        {
            auto type = library->get_type(type_name);
            if(type.valid() && type.get_fullname() == type_name && is_window_type(type))
            {
                return type;
            }
        }
        catch(const dotnet::exception& e)
        {
            script_system::log_exception(e);
        }
    }
    return {};
}

auto editor_window_host::is_window_type(const dotnet::type& type) const -> bool
{
    return invokers_ && type.valid() && !type.is_abstract() && type.is_derived_from(invokers_->window_type);
}

auto editor_window_host::make_object(rtti::context& ctx, const dotnet::type& type, const std::string& fields)
    -> dotnet::object
{
    dotnet::object made;
    run_in_window_scene(ctx,
                        [&]()
                        {
                            made = invokers_->make(type);
                            if(!fields.empty())
                            {
                                load_members_from_string(fields, made);
                            }
                        });
    return made;
}

auto editor_window_host::get_entry(const dotnet::type& type) -> window&
{
    auto name = type.get_fullname();
    auto& entry = windows_[name];
    if(entry.state.title.empty())
    {
        entry.state.title = type.get_name();
    }
    entry.state.type_name = std::move(name);
    return entry;
}

auto editor_window_host::make(rtti::context& ctx, window& entry, const dotnet::type& type) -> bool
{
    try
    {
        const auto made = make_object(ctx, type, entry.state.fields);
        entry.object = dotnet::make_object_pinned(made);
        entry.failure.reset();
        // The type is back: its next disappearance is logged again.
        reported_missing_.erase(entry.state.type_name);
        run_in_window_scene(ctx,
                            [&]()
                            {
                                invokers_->enable(made);
                            });
        return true;
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
    }
    // A window whose OnEnable threw is let go without its OnDisable: its kept fields stay as they were.
    entry.object.reset();
    entry.has_focus = false;
    return false;
}

void editor_window_host::drop(rtti::context& ctx, window& entry)
{
    if(!entry.object || entry.is_dropping)
    {
        return;
    }
    entry.is_dropping = true;
    const auto object = entry.object->get_object();
    if(invokers_)
    {
        try
        {
            run_in_window_scene(ctx,
                                [&]()
                                {
                                    invokers_->disable(object);
                                });
        }
        catch(const dotnet::exception& e)
        {
            script_system::log_exception(e);
        }
    }
    std::string saved;
    run_in_window_scene(ctx,
                        [&]()
                        {
                            saved = save_members_to_string(object);
                        });
    if(!saved.empty())
    {
        entry.state.fields = std::move(saved);
    }
    entry.object.reset();
    entry.is_dropping = false;
    entry.has_focus = false;
}

void editor_window_host::close_now(rtti::context& ctx, window& entry)
{
    entry.wants_close = false;
    entry.wants_focus = false;
    entry.failure.reset();
    entry.state.is_open = false;
    drop(ctx, entry);
    store(ctx, true);
}

void editor_window_host::draw_window(rtti::context& ctx, custom_editor_host& custom_editors, window& entry)
{
    const std::string window_name = editor_windows_detail::get_window_label(entry.state.title, entry.state.type_name);
    const float font_size = ImGui::GetFontSize();
    ImGui::SetNextWindowSize(ImVec2(font_size * 28.0f, font_size * 24.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    const ImGuiID first_dock_id = dockspace::get_script_window_dock_id();
    if(first_dock_id != 0)
    {
        ImGui::SetNextWindowDockID(first_dock_id, ImGuiCond_FirstUseEver);
        // The position above is where the window floats once it leaves the dock; it does not undock the window.
        ImGui::GetCurrentContext()->NextWindowData.PosUndock = false;
    }
    if(entry.wants_focus)
    {
        ImGui::SetNextWindowFocus();
        entry.wants_focus = false;
    }
    bool is_open = true;
    const bool is_visible = ImGui::Begin(window_name.c_str(), &is_open);
    entry.has_focus = is_visible && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if(is_visible)
    {
        if(!entry.object || !invokers_)
        {
            draw_waiting(ctx);
        }
        else if(entry.failure)
        {
            draw_failure(entry);
        }
        else
        {
            const editor_window_request request{entry.state.type_name,
                                                entry.object,
                                                script_commands::get_scene(ctx)};
            const auto object = entry.object->get_object();
            entry.failure = custom_editors.draw_window(ctx,
                                                       request,
                                                       [&]()
                                                       {
                                                           invokers_->draw(object);
                                                       });
        }
    }
    ImGui::End();
    if(!is_open)
    {
        entry.wants_close = true;
    }
}

void editor_window_host::draw_waiting(rtti::context& ctx)
{
    const char* note = editor_script_system::has_compilation_errors(ctx)
                           ? "This window shows again once the editor scripts build without errors. The Console "
                             "lists the errors."
                           : "This window waits for the editor scripts to load.";
    ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_muted_text_color());
    ImGui::TextWrapped("%s", note);
    ImGui::PopStyleColor();
}

void editor_window_host::draw_failure(window& entry)
{
    const auto& failure = *entry.failure;
    draw_inspector_help_box(
        "##editor_window_failed",
        ICON_MDI_ALERT_CIRCLE,
        imgui_style::get_error_color_u32(),
        fmt::format("{} Its contents show again after Retry or the next script reload.",
                    editor_windows_detail::end_window_sentence(
                        fmt::format("The OnGUI of {} threw {}", entry.state.type_name, failure.summary))));
    if(ImGui::TreeNode("Details"))
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(failure.details.c_str());
        ImGui::PopTextWrapPos();
        ImGui::TreePop();
    }
    if(ImGui::Button("Retry"))
    {
        entry.failure.reset();
    }
    ImGui::SetItemTooltipEx("%s", "Runs the window's OnGUI again.");
}

void editor_window_host::run_in_window_scene(rtti::context& ctx, const std::function<void()>& run)
{
    auto* scn = script_commands::get_scene(ctx);
    if(scn != nullptr)
    {
        ctx.get_cached<script_system>().run_in_script_scene(*scn, run);
        return;
    }
    run();
}

void editor_window_host::store(rtti::context& ctx, bool write_file) const
{
    if(!ctx.has<project_manager>())
    {
        return;
    }
    auto& pm = ctx.get_cached<project_manager>();
    if(!pm.has_open_project())
    {
        return;
    }
    auto& kept = pm.get_project_editor_settings().script_windows;
    kept.clear();
    for(const auto& [name, entry] : windows_)
    {
        auto state = entry.state;
        // The file takes the values an open window holds now.
        if(write_file && entry.object)
        {
            std::string saved;
            run_in_window_scene(ctx,
                                [&]()
                                {
                                    saved = save_members_to_string(entry.object->get_object());
                                });
            if(!saved.empty())
            {
                state.fields = std::move(saved);
            }
        }
        kept.push_back(std::move(state));
    }
    if(write_file)
    {
        pm.save_project_editor_settings();
    }
}

} // namespace unravel
