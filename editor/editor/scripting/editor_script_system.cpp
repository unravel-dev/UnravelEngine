#include "editor_script_system.h"

#include <asset_compiler/asset_compiler.h>
#include <editor/events.h>
#include <engine/assets/asset_manager.h>
#include <engine/events.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <filesystem/filesystem.h>
#include <logging/logging.h>

#include <algorithm>
#include <utility>

namespace unravel
{
namespace
{

/// The name of the domain a library of the editor loads in.
auto get_editor_library_domain_name(const std::string& library) -> std::string
{
    return library == asset_compiler::EDITOR_SCRIPT_LIBRARY ? "Unravel.EditorTools" : "Unravel.AppEditor";
}

auto has_scripts(rtti::context& ctx, const std::string& library) -> bool
{
    return !script_system::get_library_scripts(ctx.get_cached<asset_manager>(), library).empty();
}

/// Whether the last build of the project's editor scripts is of this project: the record outlives the project it was
/// built for.
auto is_build_of_open_project(const asset_compiler::script_compilation_result& build) -> bool
{
    const auto data = fs::resolve_protocol("app:/data").lexically_normal().generic_string();
    return !build.files.empty() && fs::path(build.files.front()).lexically_normal().generic_string().starts_with(data);
}

} // namespace

auto editor_script_system::init(rtti::context& ctx) -> bool
{
    auto& ev = ctx.get_cached<events>();
    ev.on_script_library_loaded.connect(sentinel_, this, &editor_script_system::on_library_loaded);
    ev.on_script_library_unloading.connect(sentinel_, this, &editor_script_system::on_library_unloading);
    ev.on_script_recompile.connect(sentinel_, this, &editor_script_system::on_script_recompile);
    ev.on_frame_end.connect(sentinel_, this, &editor_script_system::on_frame_end);
    ev.on_project_opened.connect(sentinel_, this, &editor_script_system::on_project_opened);
    ctx.get_cached<ui_events>().on_close_project.connect(sentinel_, this, &editor_script_system::on_close_project);
    custom_editor_host::register_internal_calls();
    editor_window_host::register_internal_calls();

    // The engine's library loads while the engine's systems initialize, before this exists.
    auto& scripts = ctx.get_cached<script_system>();
    if(scripts.is_scripting_loaded())
    {
        on_library_loaded(ctx, "engine");
    }
    if(scripts.is_app_domain_loaded())
    {
        on_library_loaded(ctx, "app");
    }
    return true;
}

auto editor_script_system::deinit(rtti::context& ctx) -> bool
{
    // The project closes after this: its editor settings take the windows' values now, while their libraries are
    // loaded, and the close saves them.
    windows_.close_project(ctx);
    unload(ctx, asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY);
    unload(ctx, asset_compiler::EDITOR_SCRIPT_LIBRARY);
    sentinel_.reset();
    return true;
}

auto editor_script_system::get_project_editor_assembly() const -> dotnet::assembly
{
    const auto found = loaded_.find(asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY);
    return found == loaded_.end() ? dotnet::assembly{} : found->second.assemblies.front();
}

auto editor_script_system::get_custom_editors() -> custom_editor_host&
{
    return custom_editors_;
}

auto editor_script_system::get_editor_windows() -> editor_window_host&
{
    return windows_;
}

void editor_script_system::draw_windows(rtti::context& ctx)
{
    windows_.draw(ctx, custom_editors_);
}

auto editor_script_system::is_build_pending(const script_system& scripts) -> bool
{
    return scripts.is_build_pending(asset_compiler::EDITOR_SCRIPT_LIBRARY) ||
           scripts.is_build_pending(asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY);
}

auto editor_script_system::get_last_builds(rtti::context& ctx) -> std::vector<asset_compiler::script_compilation_result>
{
    std::vector<asset_compiler::script_compilation_result> builds;
    for(const std::string library : {asset_compiler::EDITOR_SCRIPT_LIBRARY, asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY})
    {
        auto last = asset_compiler::get_last_script_compilation(library);
        const bool counts = last.has_run && !last.files.empty() && has_scripts(ctx, library) &&
                            (library != asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY || is_build_of_open_project(last));
        if(counts)
        {
            builds.push_back(std::move(last));
        }
    }
    return builds;
}

auto editor_script_system::has_compilation_errors(rtti::context& ctx) -> bool
{
    const auto builds = get_last_builds(ctx);
    return std::any_of(builds.begin(),
                       builds.end(),
                       [](const asset_compiler::script_compilation_result& build)
                       {
                           return !build.succeeded;
                       });
}

void editor_script_system::on_library_loaded(rtti::context& ctx, const std::string& library)
{
    if(library == "engine")
    {
        load_or_build(ctx, asset_compiler::EDITOR_SCRIPT_LIBRARY);
    }
    else if(library == "app")
    {
        load_or_build(ctx, asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY);
    }
}

void editor_script_system::on_library_unloading(rtti::context& ctx, const std::string& library)
{
    // Editors keep the scripts they draw, and windows the types of their libraries: they go before any library does.
    windows_.drop_windows(ctx);
    custom_editors_.clear();
    // A library built against the one going would keep it loaded.
    if(library == "app" || library == "engine")
    {
        unload(ctx, asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY);
    }
    if(library == "engine")
    {
        unload(ctx, asset_compiler::EDITOR_SCRIPT_LIBRARY);
    }
}

void editor_script_system::on_script_recompile(rtti::context& ctx, const std::string& library, uint64_t version)
{
    (void)version;
    if(library == asset_compiler::EDITOR_SCRIPT_LIBRARY)
    {
        // The project's editor scripts are built against the editor's: they go first and come back with a build
        // against the new one.
        unload(ctx, asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY);
        unload(ctx, asset_compiler::EDITOR_SCRIPT_LIBRARY);
        load_or_build(ctx, asset_compiler::EDITOR_SCRIPT_LIBRARY);
        load_or_build(ctx, asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY);
    }
    else if(library == asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY)
    {
        unload(ctx, asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY);
        load_or_build(ctx, asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY);
    }
}

void editor_script_system::on_frame_end(rtti::context& ctx, const frame_times& times)
{
    (void)times;
    custom_editors_.end_frame();
    recheck_windows(ctx);
}

void editor_script_system::on_project_opened(rtti::context& ctx)
{
    // The project's editor libraries may have loaded during the open, before its editor settings did.
    const bool settled = are_libraries_settled(ctx);
    windows_.open_project(ctx, settled);
    needs_window_recheck_ = !settled;
}

void editor_script_system::on_close_project(rtti::context& ctx)
{
    windows_.close_project(ctx);
}

auto editor_script_system::are_references_loaded(rtti::context& ctx, const std::string& library) const -> bool
{
    const auto& scripts = ctx.get_cached<script_system>();
    if(!scripts.is_scripting_loaded())
    {
        return false;
    }
    if(library != asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY)
    {
        return true;
    }
    return scripts.is_app_domain_loaded() && (loaded_.contains(asset_compiler::EDITOR_SCRIPT_LIBRARY) ||
                                              !has_scripts(ctx, asset_compiler::EDITOR_SCRIPT_LIBRARY));
}

void editor_script_system::load_or_build(rtti::context& ctx, const std::string& library)
{
    auto& scripts = ctx.get_cached<script_system>();
    if(!are_references_loaded(ctx, library))
    {
        // It loads once they have (on_library_loaded, on_script_recompile). A build that finished meanwhile goes into
        // place now, so nothing waits for its reload.
        scripts.install_library(library);
        // Windows of the libraries still loaded open again; the others wait for theirs.
        make_windows(ctx);
        return;
    }
    if(!has_scripts(ctx, library))
    {
        // Installing the empty build ends the reload it waits for; a build left from scripts that are gone would load
        // otherwise.
        unload(ctx, library);
        script_system::remove_compiled_lib(scripts.install_library(library));
        // The window types it held are gone.
        make_windows(ctx);
        return;
    }
    if(!script_system::is_library_current(ctx, library, script_system::get_script_debug_mode()))
    {
        script_system::set_needs_recompile(library);
        make_windows(ctx);
        return;
    }
    unload(ctx, library);
    load(ctx, library);
    make_windows(ctx);
}

void editor_script_system::load(rtti::context& ctx, const std::string& library)
{
    auto& scripts = ctx.get_cached<script_system>();
    const auto file = scripts.install_library(library);
    fs::error_code ec;
    if(!fs::exists(file, ec))
    {
        return;
    }
    loaded_library loaded;
    try
    {
        loaded.domain = std::make_unique<dotnet::domain>(get_editor_library_domain_name(library));
        if(library == asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY)
        {
            // Its scripts use the game's libraries too.
            script_system::add_plugin_search_paths(*loaded.domain,
                                                   fs::resolve_protocol(script_system::get_lib_compiled_key("app")));
        }
        loaded.assemblies = script_system::load_library(*loaded.domain, file);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
        return;
    }
    if(library == asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY)
    {
        for(const auto& assembly : loaded.assemblies)
        {
            warn_about_component_types(scripts, assembly);
        }
    }
    // Both libraries declare menu items: the editor's own samples and the project's tools.
    scripts.set_command_library(library, loaded.assemblies);
    if(library == asset_compiler::EDITOR_SCRIPT_LIBRARY)
    {
        custom_editors_.on_api_loaded(loaded.assemblies.front());
        windows_.on_api_loaded(loaded.assemblies.front());
    }
    loaded_[library] = std::move(loaded);
    update_custom_editor_libraries();
    APPLOG_TRACE("Loaded the {} script library.", library);
}

void editor_script_system::unload(rtti::context& ctx, const std::string& library)
{
    const auto found = loaded_.find(library);
    if(found == loaded_.end())
    {
        return;
    }
    if(ctx.has<script_system>())
    {
        ctx.get_cached<script_system>().set_command_library(library, {});
    }
    // Windows, editors and their registrations hold the library's types.
    windows_.drop_windows(ctx);
    if(library == asset_compiler::EDITOR_SCRIPT_LIBRARY)
    {
        custom_editors_.on_api_unloading();
        windows_.on_api_unloading();
    }
    else
    {
        custom_editors_.clear();
    }
    // The assemblies go before their domain, whose unload checks that nothing keeps them.
    found->second.assemblies.clear();
    loaded_.erase(found);
    update_custom_editor_libraries();
    APPLOG_TRACE("Unloaded the {} script library.", library);
}

void editor_script_system::update_custom_editor_libraries()
{
    std::vector<dotnet::assembly> libraries;
    for(const std::string library : {asset_compiler::EDITOR_SCRIPT_LIBRARY, asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY})
    {
        const auto found = loaded_.find(library);
        if(found != loaded_.end())
        {
            const auto& assemblies = found->second.assemblies;
            libraries.insert(libraries.end(), assemblies.begin(), assemblies.end());
        }
    }
    windows_.set_libraries(libraries);
    custom_editors_.set_libraries(std::move(libraries));
}

auto editor_script_system::are_libraries_settled(rtti::context& ctx) const -> bool
{
    const auto& scripts = ctx.get_cached<script_system>();
    if(is_build_pending(scripts))
    {
        return false;
    }
    for(const std::string library : {asset_compiler::EDITOR_SCRIPT_LIBRARY, asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY})
    {
        if(!loaded_.contains(library) && has_scripts(ctx, library))
        {
            return false;
        }
    }
    return true;
}

void editor_script_system::make_windows(rtti::context& ctx)
{
    const bool settled = are_libraries_settled(ctx);
    windows_.make_windows(ctx, settled);
    // A load inside a build's own event still counts that build as running.
    needs_window_recheck_ = !settled;
}

void editor_script_system::recheck_windows(rtti::context& ctx)
{
    // Not settled for want of a build that failed or is queued: the load after that build makes them.
    if(std::exchange(needs_window_recheck_, false) && are_libraries_settled(ctx))
    {
        windows_.make_windows(ctx, true);
    }
}

void editor_script_system::warn_about_component_types(script_system& scripts, const dotnet::assembly& assembly)
{
    try
    {
        for(const auto& type : scripts.get_addable_script_component_types(assembly))
        {
            const auto name = type.get_fullname();
            if(warned_component_types_.insert(name).second)
            {
                APPLOG_WARNING("The script '{0}' is in a folder named {1}, so it is an editor script, and an entity "
                               "cannot take it. Move its file out of the {1} folder to add it to entities.",
                               name,
                               asset_compiler::EDITOR_SCRIPT_FOLDER);
            }
        }
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
    }
}

} // namespace unravel
