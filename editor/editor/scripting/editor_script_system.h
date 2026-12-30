#pragma once

#include "custom_editors.h"
#include "editor_windows.h"

#include <asset_compiler/asset_compiler.h>
#include <context/context.hpp>
#include <dotnetpp/dotnetpp.h>
#include <engine/frame_times.h>

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace unravel
{

struct script_system;

/**
 * @brief Loads the editor's script libraries: the editor's C# API (namespace Unravel.EditorTools, the scripts of
 *        editor:/data) and the open project's editor scripts (its scripts under folders named Editor). The script
 *        system builds them as it builds the others (asset_compiler::register_editor_script_libraries); this loads
 *        each in a domain of its own after the libraries it is built against and unloads it before them, following
 *        the script system's library events. A build of the editor scripts alone reloads their library and nothing
 *        else: the scenes and the undo history stay. Neither library ships.
 */
class editor_script_system
{
public:
    /// Follows the script system's library events and loads the editor's libraries that are already built against
    /// the loaded ones.
    auto init(rtti::context& ctx) -> bool;
    /// Unloads both libraries, the project's before the editor's.
    auto deinit(rtti::context& ctx) -> bool;

    /// The library of the project's editor scripts, while it is loaded.
    auto get_project_editor_assembly() const -> dotnet::assembly;

    /// The C# custom editors of the loaded editor libraries, which the Inspector draws scripts with.
    auto get_custom_editors() -> custom_editor_host&;

    /// The C# editor windows of the loaded editor libraries.
    auto get_editor_windows() -> editor_window_host&;

    /// Draws the open editor windows; once a frame, after the editor's panels. Main thread.
    void draw_windows(rtti::context& ctx);

    /// True while a build of an editor library is queued or running, or a finished one waits to load. Main thread.
    static auto is_build_pending(const script_system& scripts) -> bool;

    /// The last builds of the editor's libraries that hold scripts now: the editor's API, and the project's editor
    /// scripts when that build was of this project. Main thread.
    static auto get_last_builds(rtti::context& ctx) -> std::vector<asset_compiler::script_compilation_result>;

    /// True when one of get_last_builds failed. Main thread.
    static auto has_compilation_errors(rtti::context& ctx) -> bool;

private:
    struct loaded_library
    {
        std::unique_ptr<dotnet::domain> domain;
        /// The library's own assembly, then its parts'.
        std::vector<dotnet::assembly> assemblies;
    };

    void on_library_loaded(rtti::context& ctx, const std::string& library);
    void on_library_unloading(rtti::context& ctx, const std::string& library);
    void on_script_recompile(rtti::context& ctx, const std::string& library, uint64_t version);
    void on_frame_end(rtti::context& ctx, const frame_times& times);
    void on_project_opened(rtti::context& ctx);
    void on_close_project(rtti::context& ctx);

    /// Whether every library @p library is built against is loaded: the engine's, and for the project's editor
    /// scripts the game's and the editor's API when it has scripts.
    auto are_references_loaded(rtti::context& ctx, const std::string& library) const -> bool;

    /// Loads @p library's last build when it is current, else queues a build, which loads it once it succeeds. A
    /// library without scripts has nothing to load.
    void load_or_build(rtti::context& ctx, const std::string& library);
    void load(rtti::context& ctx, const std::string& library);
    void unload(rtti::context& ctx, const std::string& library);
    /// Gives the custom editors and the windows the editor libraries loaded now, the editor's API first.
    void update_custom_editor_libraries();
    /// Whether every editor library that holds scripts is loaded and no build of one is pending: a window type none
    /// of them holds then is gone.
    auto are_libraries_settled(rtti::context& ctx) const -> bool;
    /// Makes the open windows that are not made, once a library loaded or a load ended without one.
    void make_windows(rtti::context& ctx);
    /// Looks again at the windows waiting for a type once the libraries are settled; at the end of a frame.
    void recheck_windows(rtti::context& ctx);
    /// Logs once for each script component type of the project's editor scripts that an entity cannot take there.
    void warn_about_component_types(script_system& scripts, const dotnet::assembly& assembly);

    std::map<std::string, loaded_library> loaded_;
    custom_editor_host custom_editors_;
    editor_window_host windows_;
    /// Whether windows were made while the libraries were not settled: the next frame looks at them again.
    bool needs_window_recheck_{};
    std::set<std::string> warned_component_types_;
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

} // namespace unravel
