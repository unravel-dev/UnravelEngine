#include "script_system.h"
#include <string_utils/utils.h>
#include <engine/animation/ecs/components/animation_component.h>
#include "engine/assets/impl/asset_extensions.h"
#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/play_mode.h>
#include <engine/loading_screen.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/physics/ecs/systems/physics_system.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/ecs/components/particle_emitter_component.h>
#include <engine/rendering/ecs/systems/particle_system.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/scripting/ecs/components/script_component.h>
#include <engine/scripting/script.h>

#include "dotnet_install_help.h"
#include "script_value_encoding.h"
#include "bindings/material_script_helpers.h"
#include "bindings/script_bindings.h"
#include "bindings/script_glue_common.h"


#include <dotnetpp/dotnetpp.h>


#include <core/base/platform/config.hpp>
#include <filesystem/mirror.h>
#include <filesystem/filesystem.h>
#include <hpp/optional.hpp>
#include <hpp/string_view.hpp>
#include <logging/logging.h>
#include <seq/seq.h>
#include <simulation/simulation.h>
#include <uuid/generate_uuid.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <iterator>

namespace unravel
{
namespace
{

enum class recompile_command : int
{
    none,
    compile_at_schedule,
    compile_now,
};

std::chrono::milliseconds check_interval(50);
std::atomic_bool initted{};
// How often a wait for a script build redraws the loading screen.
constexpr std::chrono::milliseconds compilation_poll_interval(16);

std::atomic<recompile_command> needs_recompile{};
std::mutex container_mutex;
std::vector<std::string> needs_to_recompile;

/// What a protocol's library was last built from. Every change queued for its sources bumps
/// source_generation and a build records the generation it read, so the library is current when
/// its last build succeeded from the latest generation. The sources' stamp also catches a file
/// saved that the watcher has not reported yet.
struct library_build
{
    uint64_t source_generation{};
    uint64_t built_generation{};
    uint64_t sources_stamp{};
    /// The installs of its references (library_installs) that were in place when the last build read them.
    std::map<std::string, uint64_t> reference_installs;
    bool is_built{};
    bool is_debug{};
};

/// Guarded by container_mutex.
std::map<std::string, library_build> library_builds;

/// How many builds of each library were moved to its compiled key (script_system::install_library): a library built
/// against another is out of date once a newer build of that one is in place. Guarded by container_mutex.
std::map<std::string, uint64_t> library_installs;

/// The libraries the script system builds: the engine's, the app's, and the ones registered besides them.
struct library_registry
{
    std::mutex mutex;
    std::vector<script_system::library_desc> libraries{
        {.name = "engine", .protocol = "engine"},
        {.name = "app", .protocol = "app", .references = {"engine"}},
    };
};

/// Moves the libraries a build put beside the script library at @p from to the one at @p to, in place of those it has. A
/// build without any leaves an empty folder, and one that brought none at all leaves those of @p to as they are.
void install_plugins(const fs::path& from, const fs::path& to)
{
    const auto brought = script_system::get_plugin_folder(from);
    fs::error_code ec;
    if(!fs::exists(brought, ec))
    {
        return;
    }
    fs::mirror_stats stats;
    if(!fs::mirror_directory(brought, script_system::get_plugin_folder(to), {}, stats, ec))
    {
        APPLOG_ERROR("The libraries the scripts use could not be updated: {}. When the program has one loaded, restart it.",
                     ec.message());
        return;
    }
    fs::remove_all(brought, ec);
}

/// Loads the .NET libraries of the script library at @p lib into @p domain, before its scripts: another domain whose
/// scripts use one then shares it. One that does not load is reported, and the scripts load all the same.
void load_plugins(const dotnet::domain& domain, const fs::path& lib)
{
    std::vector<fs::path> files;
    fs::error_code ec;
    for(const auto& entry : fs::directory_iterator(script_system::get_plugin_folder(lib), ec))
    {
        if(entry.is_regular_file(ec) && script_system::is_plugin_file(lib, entry.path()))
        {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());
    for(const auto& file : files)
    {
        try
        {
            (void)domain.get_assembly(file.string());
        }
        catch(const dotnet::exception& e)
        {
            APPLOG_ERROR("The library {} could not be loaded: {}", file.filename().string(), e.what());
        }
    }
}

/// Whether loading a build of @p library reloads the scenes: the engine's and the game's libraries, which this system
/// loads itself. Whoever registers another library (register_library) loads it.
auto is_scene_script_library(const std::string& library) -> bool
{
    return library == "engine" || library == "app";
}

/// Takes the queued libraries that build now, leaving the others queued: while @p game_libraries_wait, the engine's
/// and the game's stay.
auto take_queued_script_libraries(bool game_libraries_wait) -> std::vector<std::string>
{
    std::lock_guard<std::mutex> lock(container_mutex);
    std::vector<std::string> taken;
    std::erase_if(needs_to_recompile,
                  [&](const std::string& library)
                  {
                      if(game_libraries_wait && is_scene_script_library(library))
                      {
                          return false;
                      }
                      taken.push_back(library);
                      return true;
                  });
    if(!needs_to_recompile.empty())
    {
        needs_recompile = recompile_command::compile_at_schedule;
    }
    return taken;
}

auto get_library_registry() -> library_registry&
{
    static library_registry registry;
    return registry;
}

/// The registered library named @p library, copied, or empty when none is.
auto find_registered_library(const std::string& library) -> hpp::optional<script_system::library_desc>
{
    auto& registry = get_library_registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    for(const auto& desc : registry.libraries)
    {
        if(desc.name == library)
        {
            return desc;
        }
    }
    return {};
}

/// The result of a script build, with the loading screen drawn while it runs: a build takes
/// seconds and reports nothing on its own.
auto wait_for_compilation(rtti::context& ctx, tpp::job_future<bool> job) -> bool
{
    auto& ls = ctx.get_cached<loading_screen>();
    while(!job.is_ready())
    {
        job.wait_for(compilation_poll_interval);
        ls.refresh();
    }
    return job.get();
}

/// Caller holds container_mutex. The libraries built against this one see its change once a build of it is installed
/// (library_installs).
void mark_sources_changed(const std::string& library)
{
    ++library_builds[library].source_generation;
}

/// The installs of @p library's references in place now. Caller holds container_mutex.
auto get_reference_installs(const std::string& library) -> std::map<std::string, uint64_t>
{
    std::map<std::string, uint64_t> installs;
    for(const auto& reference : script_system::get_library_references(library))
    {
        installs[reference] = library_installs[reference];
    }
    return installs;
}

auto get_source_generation(const std::string& protocol) -> uint64_t
{
    std::lock_guard<std::mutex> lock(container_mutex);
    return library_builds[protocol].source_generation;
}

void record_library_build(const std::string& protocol,
                          uint64_t generation,
                          uint64_t sources_stamp,
                          std::map<std::string, uint64_t> reference_installs,
                          bool debug,
                          bool is_built)
{
    std::lock_guard<std::mutex> lock(container_mutex);
    auto& build = library_builds[protocol];
    build.built_generation = generation;
    build.sources_stamp = sources_stamp;
    build.reference_installs = std::move(reference_installs);
    build.is_debug = debug;
    build.is_built = is_built;
}

/// The keys of what a build of the library reads: its scripts, and the .NET and native libraries they can use, which for
/// a protocol's other library are those of the protocol's own library too.
auto list_build_inputs(asset_manager& am, const std::string& library) -> std::vector<std::string>
{
    auto keys = script_system::get_library_scripts(am, library);
    const auto protocol = script_system::get_library_protocol(library);
    for(const auto& asset : am.get_assets<plugin_library>(protocol))
    {
        const auto owner = script_system::get_script_library(asset.id());
        if(owner == library || owner == protocol)
        {
            keys.push_back(asset.id());
        }
    }
    return keys;
}

/// A digest of the library's build inputs as they are on disk, their paths and write times; it
/// does not depend on the order the asset manager lists them in.
auto get_sources_stamp(asset_manager& am, const std::string& library) -> uint64_t
{
    constexpr uint64_t mix = 0x9E3779B97F4A7C15ull;
    uint64_t stamp = 0;
    for(const auto& key : list_build_inputs(am, library))
    {
        const auto path = fs::resolve_protocol(key);
        fs::error_code ec;
        const auto write_time = uint64_t(fs::last_write_time(path, ec).time_since_epoch().count());
        uint64_t entry = uint64_t(std::hash<std::string>{}(path.string()));
        entry ^= write_time + mix + (entry << 6) + (entry >> 2);
        stamp ^= entry * mix;
    }
    return stamp;
}

/// Longest a scheduled build waits for script files on their way to the asset manager, so a file whose asset
/// compile failed does not hold every later build back.
constexpr std::chrono::seconds SOURCE_WAIT_LIMIT(10);

auto is_script_source(const std::string& location) -> bool
{
    const auto extension = fs::path(location).extension().generic_string();
    const auto& formats = ex::get_suported_formats<script>();
    return std::find(formats.begin(), formats.end(), extension) != formats.end();
}

/// How many script files the protocol's asset database and the asset manager disagree on. A batch of scripts (an
/// import, a package, a pull) enters the database at once, but each file reaches the asset manager, which a build
/// reads its sources from, only when its own asset compile has finished, behind the compile jobs queued before it.
/// A build in between reads part of the batch and fails on the types the rest declares.
auto count_sources_in_flight(asset_manager& am, const std::string& library) -> std::size_t
{
    const auto keys = script_system::get_library_scripts(am, library);
    std::set<std::string> loaded(keys.begin(), keys.end());
    std::size_t not_loaded = 0;
    for(const auto& location : am.get_all_assets(script_system::get_library_protocol(library) + ":/"))
    {
        if(is_script_source(location) && script_system::get_script_library(location) == library &&
           loaded.erase(location) == 0)
        {
            ++not_loaded;
        }
    }
    return not_loaded + loaded.size();
}

// Guards the files every build of a script library writes: the compiler output at a fixed
// temp path (the pdb stays there, so the dll's debug entry keeps pointing at it) and the temp
// compiled key it is copied to, which domain loads copy into place. A build holds it for its
// whole run and reads the sources only once it has it, so the last build to run compiles the
// latest change and nothing older overwrites it. One lock for every protocol: app builds also
// read the engine library that engine domain loads copy into place.
std::mutex library_files_mutex;

/// Builds script libraries; installed through set_library_builder by a host that builds scripts, empty elsewhere.
script_system::library_builder script_library_builder;

/// Files that belong to one build of a script library dll: its debug symbols (portable pdb
/// from csc and newer mcs, mdb from older mcs) and its XML docs.
auto get_lib_companion_files(const fs::path& lib) -> std::array<fs::path, 3>
{
    auto pdb = lib;
    pdb.replace_extension(".pdb");
    auto mdb = lib;
    mdb.concat(".mdb");
    auto xml = lib;
    xml.replace_extension(".xml");
    return {pdb, mdb, xml};
}

/// The end of a script library's file name, after the library's name.
constexpr const char* LIBRARY_FILE_SUFFIX = "-script.dll";

void remove_library_file(const fs::path& file)
{
    fs::error_code er;
    fs::remove(file, er);
    for(const auto& companion : get_lib_companion_files(file))
    {
        fs::remove(companion, er);
    }
}

struct library_file_copy
{
    fs::path from;
    fs::path to;
};

/// Copies library files as one: when a copy fails, the destinations get back what they held.
auto copy_library_files(const std::vector<library_file_copy>& copies) -> bool
{
    fs::error_code er;
    const auto backup = fs::temp_directory_path(er) / ("unravel-script-install-" + hpp::to_string(generate_uuid()));
    fs::create_directories(backup, er);
    bool is_copied = std::all_of(copies.begin(),
                                 copies.end(),
                                 [&](const library_file_copy& copy)
                                 {
                                     return !fs::exists(copy.to, er) ||
                                            script_system::copy_library_file(copy.to, backup / copy.to.filename());
                                 });
    for(size_t index = 0; is_copied && index < copies.size(); ++index)
    {
        is_copied = script_system::copy_library_file(copies[index].from, copies[index].to);
        // The file that failed may hold a part of the new one.
        for(size_t touched = 0; !is_copied && touched <= index; ++touched)
        {
            const auto& to = copies[touched].to;
            if(!script_system::copy_library_file(backup / to.filename(), to))
            {
                remove_library_file(to);
            }
        }
    }
    fs::remove_all(backup, er);
    return is_copied;
}

/// What the file names of the parts of the library at @p lib start with ("app." for app-script.dll).
auto get_part_file_prefix(const fs::path& lib) -> std::string
{
    auto name = lib.filename().string();
    if(hpp::string_view(name).ends_with(LIBRARY_FILE_SUFFIX))
    {
        name.resize(name.size() - std::strlen(LIBRARY_FILE_SUFFIX));
    }
    return name + ".";
}

std::atomic_bool debug_mode{true};

auto print_assembly_info(const dotnet::assembly& assembly)
{
    std::stringstream ss;
    auto refs = assembly.dump_references();

    ss << fmt::format(" ----- References -----");

    for(const auto& ref : refs)
    {
        ss << fmt::format("\n{}", ref);
    }

    APPLOG_TRACE("\n{}", ss.str());

    auto types = assembly.get_types();

    ss = {};
    ss << fmt::format(" ----- Types -----");

    for(const auto& type : types)
    {
        ss << fmt::format("\n{}", type.get_fullname());
        ss << fmt::format("\n sizeof {}", type.get_sizeof());
        ss << fmt::format("\n alignof {}", type.get_alignof());

        {
            auto attribs = type.get_attributes();
            for(const auto& attrib : attribs)
            {
                ss << fmt::format("\n - Attribute : {}", attrib.get_type().get_fullname());
            }
        }

        auto fields = type.get_fields();
        for(const auto& field : fields)
        {
            ss << fmt::format("\n - Field : {}", field.get_name());

            auto attribs = field.get_attributes();
            for(const auto& attrib : attribs)
            {
                ss << fmt::format("\n -- Attribute : {}", attrib.get_type().get_fullname());
            }
        }

        auto properties = type.get_properties();
        for(const auto& prop : properties)
        {
            ss << fmt::format("\n - Property : {}", prop.get_name());

            auto attribs = prop.get_attributes();
            for(const auto& attrib : attribs)
            {
                ss << fmt::format("\n -- Attribute : {}", attrib.get_type().get_fullname());
            }
        }
    }
    APPLOG_TRACE("\n{}", ss.str());
}

/// The timing values the managed Time class reads for a frame that advances the play clock from
/// @p elapsed by @p times.
auto make_frame_update_data(rtti::context& ctx, delta_t elapsed, const frame_times& times)
    -> script_system::frame_update_data
{
    const auto& sim = ctx.get_cached<simulation>();
    script_system::frame_update_data data;
    data.time = elapsed.count();
    data.delta_time = times.scaled.count();
    data.time_scale = sim.get_time_scale();
    data.frame_count = sim.get_frame();
    data.unscaled_delta_time = times.unscaled.count();
    data.realtime_since_startup = std::chrono::duration_cast<delta_t>(sim.get_time_since_launch()).count();
    data.fixed_delta_time = ctx.get_cached<physics_system>().get_fixed_steps().step_seconds;
    return data;
}

/// The frame times scripts see: none pass in the first frame of play, where a mid-frame enter_running could not
/// zero the game time, so Start() integrates no motion.
auto get_script_frame_times(const play_mode& play, const frame_times& times) -> frame_times
{
    frame_times script_times = times;
    if(play.frames_running() == 0)
    {
        script_times.scaled = {};
        script_times.unscaled = {};
    }
    return script_times;
}

void invoke_play_hook(dotnet::method_invoker<void()>& hook)
{
    if(!hook.valid())
    {
        return;
    }
    try
    {
        hook();
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
    }
}

} // namespace

void script_system::log_exception(const dotnet::exception& e,
                                  const std::string& context,
                                  const hpp::source_location& loc)
{
    auto frame = dotnet::extract_relevant_stack_frame(e.what());
    const std::string message = context.empty() ? std::string(e.what()) : fmt::format("{}: {}", context, e.what());
    if(!frame.file_name.empty())
    {
        APPLOG_ERROR_LOC(frame.file_name.c_str(), frame.line, frame.function_name.c_str(), message);
    }
    else
    {
        APPLOG_ERROR_LOC(loc.file_name(), int(loc.line()), loc.function_name(), message);
    }
}

void script_system::log_script_exception(const dotnet::exception& e,
                                         const dotnet::object& script,
                                         const entt::handle& owner,
                                         const hpp::source_location& loc)
{
    std::string context = script.valid() ? script.get_type().get_fullname() : std::string("A script");
    if(const auto* tag = owner ? owner.try_get<tag_component>() : nullptr)
    {
        context += fmt::format(" on '{}'", tag->name);
    }
    log_exception(e, context, loc);
}

auto script_system::copy_library_file(const fs::path& from, const fs::path& to) -> bool
{
    fs::error_code er;
    if(!fs::copy_file(from, to, fs::copy_options::overwrite_existing, er))
    {
        return false;
    }
    fs::last_write_time(to, fs::last_write_time(from, er), er);
    const auto from_companions = get_lib_companion_files(from);
    const auto to_companions = get_lib_companion_files(to);
    for(size_t i = 0; i < from_companions.size(); ++i)
    {
        // A companion this build did not produce (a release build writes no symbols) must not
        // survive from an older build: the loaders pair the dll with any symbols beside it.
        if(!fs::copy_file(from_companions[i], to_companions[i], fs::copy_options::overwrite_existing, er))
        {
            fs::remove(to_companions[i], er);
        }
    }
    return true;
}

auto script_system::copy_compiled_lib(const fs::path& from, const fs::path& to) -> bool
{
    std::vector<library_file_copy> copies{{from, to}};
    std::set<fs::path> parts;
    const auto from_prefix = get_part_file_prefix(from);
    for(const auto& part : find_library_parts(from))
    {
        const auto name = get_part_file_prefix(to) + part.filename().string().substr(from_prefix.size());
        parts.insert(to.parent_path() / name);
        copies.push_back({part, to.parent_path() / name});
    }
    const auto old_parts = find_library_parts(to);
    // Only a library with parts can end up with files of two builds.
    if(copies.size() == 1 ? !copy_library_file(from, to) : !copy_library_files(copies))
    {
        return false;
    }
    for(const auto& copy : copies)
    {
        remove_library_file(copy.from);
    }
    // A part the new build does not have would load beside it.
    for(const auto& part : old_parts)
    {
        if(parts.count(part) == 0)
        {
            remove_library_file(part);
        }
    }
    return true;
}

void script_system::remove_compiled_lib(const fs::path& lib)
{
    for(const auto& file : get_library_files(lib))
    {
        remove_library_file(file);
    }
}

auto script_system::get_library_part_file(const fs::path& lib, const std::string& part) -> fs::path
{
    return lib.parent_path() / (get_part_file_prefix(lib) + part + LIBRARY_FILE_SUFFIX);
}

auto script_system::is_library_file(const fs::path& lib, const fs::path& file) -> bool
{
    const auto name = file.filename().string();
    if(hpp::string_view(name).starts_with(lib.stem().string() + "."))
    {
        return true;
    }
    // A part's file or a companion of it. Another file can have a name that starts like a part's.
    auto part = file;
    if(file.extension() == ".mdb")
    {
        part.replace_extension();
    }
    else if(file.extension() == ".pdb" || file.extension() == ".xml")
    {
        part.replace_extension(".dll");
    }
    return hpp::string_view(name).starts_with(get_part_file_prefix(lib)) &&
           hpp::string_view(part.filename().string()).ends_with(LIBRARY_FILE_SUFFIX);
}

auto script_system::find_library_parts(const fs::path& lib) -> std::vector<fs::path>
{
    std::vector<fs::path> parts;
    const auto prefix = get_part_file_prefix(lib);
    fs::error_code er;
    for(const auto& entry : fs::directory_iterator(lib.parent_path(), er))
    {
        const auto name = entry.path().filename().string();
        if(hpp::string_view(name).starts_with(prefix) && hpp::string_view(name).ends_with(LIBRARY_FILE_SUFFIX))
        {
            parts.push_back(lib.parent_path() / name);
        }
    }
    std::sort(parts.begin(), parts.end());
    return parts;
}

auto script_system::get_library_files(const fs::path& lib) -> std::vector<fs::path>
{
    auto files = find_library_parts(lib);
    files.insert(files.begin(), lib);
    return files;
}

auto script_system::find_dotnet_paths(const rtti::context& ctx) -> dotnet::compiler_paths
{
    bool is_deploy_mode = ctx.has<deploy>();

    dotnet::compiler_paths result;

    if(is_deploy_mode)
    {
#if DOTNETPP_BACKEND_MONO
        auto mono_dir = fs::resolve_protocol("engine:/mono");
        result.assembly_dir = fs::absolute(mono_dir / "lib").string();
        result.config_dir = fs::absolute(mono_dir / "etc").string();
#else
        fs::error_code ec;

        // The managed bridge is shipped next to the bundled dotnet root; pass
        // its location explicitly. If missing, the loader falls back to
        // probing <exe_dir>/<bridge dir> and the working directory.
        auto bridge_dir = fs::resolve_protocol("engine:/" + std::string(dotnet::managed_runtime_dir()));
        if(fs::exists(bridge_dir, ec))
        {
            result.assembly_dir = fs::absolute(bridge_dir).string();
        }

        // Self-contained deploys bundle a pruned dotnet root (hostfxr + shared
        // framework); pass it as the dotnet root override when present,
        // otherwise fall back to a machine-wide install.
        auto dotnet_dir = fs::resolve_protocol("engine:/dotnet");
        if(fs::exists(dotnet_dir, ec))
        {
            result.config_dir = fs::absolute(dotnet_dir).string();
        }
#endif
    }
    else
    {
        const auto& names = dotnet::get_common_library_names();
        const auto& library_paths = dotnet::get_common_library_paths();
        const auto& config_paths = dotnet::get_common_config_paths();

        for(size_t i = 0; i < library_paths.size(); ++i)
        {
            const auto& library_path = library_paths.at(i);
            const auto& config_path = config_paths.at(i);
            std::vector<std::string> paths{library_path};
            auto found_library = fs::find_library(names, paths);

            if(!found_library.empty())
            {
                result.assembly_dir = fs::path(library_path).make_preferred().string();
                result.config_dir = fs::path(config_path).make_preferred().string();

                break;
            }
        }
    }

#if DOTNETPP_BACKEND_MONO
    {
        const auto& names = dotnet::get_common_executable_names();
        const auto& paths = dotnet::get_common_executable_paths();

        result.msc_executable = fs::find_program(names, paths).make_preferred().string();
    }
#endif
    // CoreCLR compiles with the dotnet of the root the runtime starts from, which init finds: a dotnet from
    // another folder would run the compiler on that folder's runtimes.

    APPLOG_TRACE("DOTNET_PATHS:");
    APPLOG_TRACE("Assembly path - {}", result.assembly_dir);
    APPLOG_TRACE("Config path - {}", result.config_dir);

    return result;
}

/*
 * automatic: leave CoreCLR alone (default). JIT platforms use the JIT;
 * no-JIT packs (iOS) enable the interpreter themselves.
 * forced: set DOTNET_InterpMode=1 for desktop testing against an
 * interpreter-capable runtime (--interpreter forced, or
 * UNRAVEL_FORCE_DOTNET_INTERPRETER).
 */
auto select_interpreter_config(const cmd_line::parser& parser) -> dotnet::interpreter_config
{
    dotnet::interpreter_config config;
#if defined(UNRAVEL_FORCE_DOTNET_INTERPRETER)
    config.interp_mode = dotnet::interpreter_config::mode::forced;
#endif
    std::string mode;
    if(parser.try_get("interpreter", mode) && mode == "forced")
    {
        config.interp_mode = dotnet::interpreter_config::mode::forced;
    }
    return config;
}

#if !DOTNETPP_BACKEND_MONO
/*
 * auto: hostfxr when the dotnet root has one (every desktop install and the default deploy),
 * the coreclr host otherwise. coreclr: start the runtime without hostfxr, as platforms that ship
 * no hostfxr must (--clr-host coreclr exercises that path on desktop). In the browser the page
 * started the runtime before the engine, so there is no choice.
 */
auto select_runtime_host(const cmd_line::parser& parser) -> dotnet::runtime_host
{
#if UNRAVEL_PLATFORM_EMSCRIPTEN
    (void)parser;
    return dotnet::runtime_host::browser;
#else
    std::string host;
    parser.try_get("clr-host", host);
    if(host == "hostfxr")
    {
        return dotnet::runtime_host::hostfxr;
    }
    if(host == "coreclr")
    {
        return dotnet::runtime_host::coreclr;
    }
    return dotnet::runtime_host::automatic;
#endif
}

auto get_runtime_host_name(dotnet::runtime_host host) -> const char*
{
    switch(host)
    {
        case dotnet::runtime_host::coreclr:
            return "coreclr";
        case dotnet::runtime_host::browser:
            return "the page";
        default:
            return "hostfxr";
    }
}
#endif

script_system::script_system(rtti::context& ctx, cmd_line::parser& parser)
{
    (void)ctx;
    parser.set_optional<std::string>("",
                                     "interpreter",
                                     "auto",
                                     "CoreCLR interpreter mode (auto|forced).");
    parser.set_optional<std::string>("",
                                     "clr-host",
                                     "auto",
                                     "How the .NET runtime is started (auto|hostfxr|coreclr).");
}

#if DOTNETPP_BACKEND_MONO
auto validate_paths(const dotnet::compiler_paths& paths) -> bool
{
    return !paths.assembly_dir.empty() && !paths.config_dir.empty() && !paths.msc_executable.empty();
}
#else
/// What scripts need of .NET here: the SDK where a library builder is installed (set_library_builder), which
/// builds them from their sources; the runtime alone elsewhere, where they run libraries built beforehand.
auto get_dotnet_requirement() -> dotnet_requirement
{
    return script_library_builder ? dotnet_requirement::sdk : dotnet_requirement::runtime;
}

/// Why the runtime did not start: none of the target version is installed, or one is and failed.
auto make_start_failure(const dotnet::compiler_paths& paths) -> loading_screen::failure
{
    const auto installs = dotnet::find_dotnet_installs(paths);
    const auto problem =
        has_runtime_for(installs, paths.dotnet_version) ? dotnet_problem::start_failed : dotnet_problem::no_runtime;
    return make_dotnet_failure(problem, get_dotnet_requirement(), installs, paths.dotnet_version);
}

/// Whether scripts can be compiled: an SDK of the target version or newer brings its C# compiler.
auto has_compiler_sdk() -> bool
{
    return !dotnet::get_compiler_sdk_version().empty();
}
#endif

auto script_system::init(rtti::context& ctx, const cmd_line::parser& parser) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    get_script_thread_id() = std::this_thread::get_id();
    ctx_ = &ctx;

    auto& ev = ctx.get_cached<events>();
    // Scripts run after the scene-system band on purpose: animation_system
    // rewrites every animated bone's local transform, so IK and other bone
    // writes issued from OnUpdate must come after it to survive the frame.
    // See frame_update_priority in engine/events.h.
    ev.on_frame_begin.connect(sentinel_, this, &script_system::on_frame_begin);
    ev.on_frame_update.connect(sentinel_, frame_update_priority::scripts, this, &script_system::on_frame_update);
    ev.on_frame_fixed_update.connect(sentinel_, this, &script_system::on_frame_fixed_update);
    ev.on_frame_update.connect(sentinel_,
                               frame_update_priority::scripts_late,
                               this,
                               &script_system::on_frame_late_update);
    ev.on_play_begin.connect(sentinel_, -1000, this, &script_system::on_play_begin);
    ev.on_play_end.connect(sentinel_, 1000, this, &script_system::on_play_end);
    ev.on_pause.connect(sentinel_, 100, this, &script_system::on_pause);
    ev.on_app_enter_background.connect(sentinel_, this, &script_system::on_app_enter_background);
    ev.on_app_enter_foreground.connect(sentinel_, this, &script_system::on_app_enter_foreground);
    ev.on_resume.connect(sentinel_, -100, this, &script_system::on_resume);

    auto mono_paths = find_dotnet_paths(ctx);

#if DOTNETPP_BACKEND_MONO
    if(!validate_paths(mono_paths))
    {
        ctx.get_cached<loading_screen>().fail(
            "Failed to locate Mono C#. Please install it from - https://www.mono-project.com/download/stable/");
        return false;
    }
#endif

    debug_config_.enable_debugging = true;

    dotnet::set_log_handler("info",
                          [](const std::string& msg)
                          {
                              APPLOG_INFO("{}", msg);
                          });
    dotnet::set_log_handler("trace",
                          [](const std::string& msg)
                          {
                              APPLOG_TRACE("{}", msg);
                          });
    dotnet::set_log_handler("warning",
                          [](const std::string& msg)
                          {
                              APPLOG_WARNING("{}", msg);
                          });
    dotnet::set_log_handler("error",
                          [](const std::string& msg)
                          {
                              APPLOG_ERROR("{}", msg);
                          });

#if !DOTNETPP_BACKEND_MONO
    mono_paths.host = select_runtime_host(parser);
#endif

    if(dotnet::init(mono_paths, debug_config_, select_interpreter_config(parser)))
    {
#if !DOTNETPP_BACKEND_MONO
        APPLOG_INFO(".NET runtime {} started through {} from {}",
                    dotnet::get_runtime_version(),
                    get_runtime_host_name(dotnet::get_runtime_host()),
                    dotnet::get_runtime_framework_dir());
        if(get_dotnet_requirement() == dotnet_requirement::sdk)
        {
            if(!has_compiler_sdk())
            {
                ctx.get_cached<loading_screen>().fail(make_dotnet_failure(dotnet_problem::no_sdk,
                                                                          dotnet_requirement::sdk,
                                                                          dotnet::find_dotnet_installs(mono_paths),
                                                                          mono_paths.dotnet_version,
                                                                          dotnet::get_runtime_version()));
                return false;
            }
            APPLOG_INFO("Scripts compile with the .NET SDK {}", dotnet::get_compiler_sdk_version());
        }
#endif
        bind_internal_calls(ctx);

        dotnet::domain::set_assemblies_path(fs::resolve_protocol(ex::get_compiled_directory("engine")).string());

        try
        {
            if(!load_engine_domain(ctx, true))
            {
                return false;
            }
        }
        catch(const dotnet::exception& e)
        {
            log_exception(e);
            return false;
        }

        initted = true;
        return true;
    }
#if DOTNETPP_BACKEND_MONO
    ctx.get_cached<loading_screen>().fail(
        "Failed to initialize Mono C#. Please install it from - https://www.mono-project.com/download/stable/");
    return false;
#else
    ctx.get_cached<loading_screen>().fail(make_start_failure(mono_paths));
    return false;
#endif
}

auto script_system::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    unload_app_domain();
    unload_engine_domain();

    dotnet::shutdown();

    return true;
}

void script_system::set_debug_config(const std::string& address, uint32_t port, uint32_t loglevel)
{
    debug_config_.address = address;
    debug_config_.port = port;
    debug_config_.loglevel = loglevel;
}

auto script_system::load_engine_domain(rtti::context& ctx, bool recompile) -> bool
{
    APPLOG_TRACE_PERF_NAMED(std::chrono::milliseconds, "Load Engine Domain");

    reloads_pending_.erase("engine");

    bool is_deploy_mode = ctx.has<deploy>();

    if(!is_deploy_mode && recompile)
    {
        bool debug = false;
#ifndef NDEBUG
        debug = get_script_debug_mode();
#endif

        if(!is_library_current(ctx, "engine", debug) && !wait_for_compilation(ctx, create_compilation_job(ctx, "engine", debug)))
        {
            return false;
        }
    }

    domain_ = std::make_unique<dotnet::domain>("Unravel.Engine");
    dotnet::domain::set_current_domain(domain_.get());

    const auto engine_script_lib = install_library("engine");

    auto assembly = domain_->get_assembly(engine_script_lib.string());
    // print_assembly_info(assembly);
    if(!is_deploy_mode)
    {
        gather_library_sources(ctx, "engine");
    }

    APPLOG_TRACE("-------------------------------------------------------------");
    APPLOG_TRACE("Loading domain {} with version: {}", domain_->get_name(), domain_->get_version());
    APPLOG_TRACE("-------------------------------------------------------------");

    cache_.update_manager_type = assembly.get_type("Unravel.Core", "SystemManager");
    cache_.component_type = assembly.get_type("Unravel.Core", "Component");
    cache_.script_component_type = assembly.get_type("Unravel.Core", "ScriptComponent");
    cache_.ui_event_manager_type = assembly.get_type("Unravel.Core", "UIEventManager");

    // Cache methods once per engine domain (avoid per-call name lookup).
    cache_.begin_frame_method = cache_.update_manager_type.get_method("internal_n2m_begin_frame", 1);
    cache_.update_method = cache_.update_manager_type.get_method("internal_n2m_update", 1);
    cache_.fixed_update_method = cache_.update_manager_type.get_method("internal_n2m_fixed_update", 1);
    cache_.late_update_method = cache_.update_manager_type.get_method("internal_n2m_late_update", 0);

    // Build the frame-hook invokers once: this runs the signature check here
    // instead of on every frame (each check costs bridge round-trips).
    cache_.begin_frame_invoker = dotnet::make_method_invoker<void(frame_update_data)>(cache_.begin_frame_method);
    cache_.update_invoker = dotnet::make_method_invoker<void(frame_update_data)>(cache_.update_method);
    cache_.fixed_update_invoker =
        dotnet::make_method_invoker<void(fixed_update_data)>(cache_.fixed_update_method);
    cache_.late_update_invoker = dotnet::make_method_invoker<void()>(cache_.late_update_method);
    cache_.allocated_bytes_invoker = dotnet::make_method_invoker<int64_t()>(
        cache_.update_manager_type.get_method("internal_n2m_allocated_bytes", 0));
    cache_.gc_collections_invoker = dotnet::make_method_invoker<int64_t()>(
        cache_.update_manager_type.get_method("internal_n2m_gc_collections", 0));
    cache_.set_profiling_invoker = dotnet::make_method_invoker<void(int32_t)>(
        cache_.update_manager_type.get_method("internal_n2m_set_profiling", 1));
    get_app_profiler()->set_script_memory_reader(
        [this]()
        {
            return read_script_memory();
        });
    cache_.begin_play_invoker =
        dotnet::make_method_invoker<void()>(cache_.update_manager_type.get_method("internal_n2m_begin_play", 0));
    cache_.application_pause_invoker = dotnet::make_method_invoker<void(int32_t)>(
        cache_.update_manager_type.get_method("internal_n2m_application_pause", 1));
    cache_.end_play_invoker =
        dotnet::make_method_invoker<void()>(cache_.update_manager_type.get_method("internal_n2m_end_play", 0));

    cache_.set_entity_method = cache_.component_type.get_method("internal_n2m_set_entity", 1);
    cache_.on_create_method = cache_.script_component_type.get_method("internal_n2m_on_create", 0);
    cache_.on_enable_method = cache_.script_component_type.get_method("internal_n2m_on_enable", 0);
    cache_.on_disable_method = cache_.script_component_type.get_method("internal_n2m_on_disable", 0);
    cache_.on_start_method = cache_.script_component_type.get_method("internal_n2m_on_start", 0);
    cache_.on_destroy_method = cache_.script_component_type.get_method("internal_n2m_on_destroy", 0);
    cache_.on_sensor_enter_method = cache_.script_component_type.get_method("internal_n2m_on_sensor_enter", 2);
    // Exits carry a contact_end_reason on top of (entity, contacts); enters do not.
    cache_.on_sensor_exit_method = cache_.script_component_type.get_method("internal_n2m_on_sensor_exit", 3);
    cache_.on_collision_enter_method =
        cache_.script_component_type.get_method("internal_n2m_on_collision_enter", 2);
    cache_.on_collision_exit_method =
        cache_.script_component_type.get_method("internal_n2m_on_collision_exit", 3);
    cache_.on_joint_break_method = cache_.script_component_type.get_method("internal_n2m_on_joint_break", 5);
    cache_.on_destructible_break_method =
        cache_.script_component_type.get_method("internal_n2m_on_destructible_break", 10);
    cache_.on_particle_events_method = cache_.script_component_type.get_method("internal_n2m_on_particle_events", 2);
    cache_.on_particle_hits_method = cache_.script_component_type.get_method("internal_n2m_on_particle_hits", 2);
    cache_.on_animation_event_method =
        cache_.script_component_type.get_method("internal_n2m_on_animation_event", 8);
    cache_.on_animation_state_method =
        cache_.script_component_type.get_method("internal_n2m_on_animation_state", 5);
    cache_.on_root_motion_method = cache_.script_component_type.get_method("internal_n2m_on_root_motion", 3);
    cache_.invoke_method = cache_.script_component_type.get_method("internal_n2m_invoke", 2);
    cache_.draw_gizmos_invoker = dotnet::make_method_invoker<void(int32_t)>(
        cache_.script_component_type.get_method("internal_n2m_draw_gizmos", 1));
    cache_.validate_invoker = dotnet::make_method_invoker<std::string()>(
        cache_.script_component_type.get_method("internal_n2m_validate", 0));
    cache_.run_command_invoker = dotnet::make_method_invoker<std::string(std::string)>(
        cache_.script_component_type.get_method("internal_n2m_run_command", 1));
    const auto script_commands_type = assembly.get_type("Unravel.Core", "ScriptCommands");
    cache_.list_commands_invoker = dotnet::make_method_invoker<std::string(dotnet::type, std::string)>(
        script_commands_type.get_method("internal_n2m_list", 2));
    cache_.run_menu_item_invoker =
        dotnet::make_method_invoker<std::string(dotnet::type, std::string, std::string, std::string)>(
            script_commands_type.get_method("internal_n2m_run_menu_item", 4));

    cache_.ui_dispatch_method = cache_.ui_event_manager_type.get_method("InternalDispatchPayload", 5);
    cache_.ui_dispatch_invoker = dotnet::make_method_invoker<ui_dispatch_signature>(cache_.ui_dispatch_method);

    cache_.ui_data_models_type = assembly.get_type("Unravel.Core", "UIDataModels");
    const auto& models = cache_.ui_data_models_type;
    cache_.ui_model_get_invoker =
        dotnet::make_method_invoker<std::string(int64_t)>(models.get_method("internal_n2m_get", 1));
    cache_.ui_model_set_invoker =
        dotnet::make_method_invoker<void(int64_t, std::string)>(models.get_method("internal_n2m_set", 2));
    cache_.ui_model_size_invoker =
        dotnet::make_method_invoker<int32_t(int64_t)>(models.get_method("internal_n2m_size", 1));
    cache_.ui_model_child_invoker =
        dotnet::make_method_invoker<int64_t(int64_t, std::string, int32_t)>(models.get_method("internal_n2m_child", 3));
    cache_.ui_model_event_invoker =
        dotnet::make_method_invoker<ui_model_event_signature>(models.get_method("internal_n2m_event", 9));
    cache_.ui_model_transform_invoker = dotnet::make_method_invoker<std::string(entt::entity, std::string, std::string)>(
        models.get_method("internal_n2m_transform", 3));
    cache_.ui_inline_event_invoker =
        dotnet::make_method_invoker<ui_inline_event_signature>(models.get_method("internal_n2m_inline_event", 7));
    cache_.ui_model_describe_invoker = dotnet::make_method_invoker<std::string(entt::entity, std::string, int32_t, int32_t)>(
        models.get_method("internal_n2m_describe", 4));

    ++libraries_version_;
    ctx.get_cached<events>().on_script_library_loaded(ctx, "engine");
    return true;
}
void script_system::update_script_profiling()
{
    const bool is_profiling = profiler_process_capture_gate_load();
    if(is_profiling == cache_.is_profiling || !cache_.set_profiling_invoker.valid())
    {
        return;
    }
    cache_.is_profiling = is_profiling;
    try
    {
        cache_.set_profiling_invoker(is_profiling ? 1 : 0);
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
}

auto script_system::read_script_memory() -> script_memory_counters
{
    script_memory_counters counters;
    try
    {
        counters.allocated_bytes = cache_.allocated_bytes_invoker();
        counters.gc_collections = cache_.gc_collections_invoker();
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
    return counters;
}

void script_system::unload_engine_domain()
{
    APPLOG_TRACE_PERF_NAMED(std::chrono::milliseconds, "Unload Engine Domain");
    if(domain_ && ctx_)
    {
        ctx_->get_cached<events>().on_script_library_unloading(*ctx_, "engine");
    }
    ++libraries_version_;
    commands_ = {};
    get_app_profiler()->set_script_memory_reader({});
    cache_ = {};
    forget_library_sources("engine");
    if(domain_)
    {
        APPLOG_TRACE("-------------------------------------------------------------");
        APPLOG_TRACE("Unloading domain {} with version: {}", domain_->get_name(), domain_->get_version());
        APPLOG_TRACE("-------------------------------------------------------------");
    }
    domain_.reset();
    dotnet::domain::set_current_domain(nullptr);
}

auto script_system::load_app_domain(rtti::context& ctx, bool recompile) -> bool
{
    APPLOG_TRACE_PERF_NAMED(std::chrono::milliseconds, "Load App Domain");

    reloads_pending_.erase("app");

    bool is_deploy_mode = ctx.has<deploy>();

    bool result = true;

    if(!is_deploy_mode && recompile)
    {
        // Entering play mode builds every queued change first (wait_for_jobs_to_finish), so the
        // library is usually current already: reload it instead of compiling the same sources again.
        if(!is_library_current(ctx, "app", get_script_debug_mode()))
        {
            result &= wait_for_compilation(ctx, create_compilation_job(ctx, "app", get_script_debug_mode()));
        }

        has_compilation_errors_ = !result;
    }

    app_domain_ = std::make_unique<dotnet::domain>("Unravel.App");
    dotnet::domain::set_current_domain(app_domain_.get());

    const auto app_script_lib = install_library("app");

    // Everything a load changes is set on this thread before the next frame reads it.
    ++libraries_version_;
    app_cache_.scriptable_component_types.clear();
    app_cache_.assemblies.clear();
    if(!is_deploy_mode && get_library_scripts(ctx.get_cached<asset_manager>(), "app").empty())
    {
        append_engine_scriptable_component_types();
        ctx.get_cached<events>().on_script_library_loaded(ctx, "app");
        return result;
    }

    fs::error_code ec;
    if(fs::exists(app_script_lib, ec))
    {
        APPLOG_TRACE("-------------------------------------------------------------");
        APPLOG_TRACE("Loading domain {} with version: {}", app_domain_->get_name(), app_domain_->get_version());
        APPLOG_TRACE("-------------------------------------------------------------");
        try
        {
            const auto assemblies = load_library(*app_domain_, app_script_lib);
            if(!is_deploy_mode)
            {
                gather_library_sources(ctx, "app");
            }

            if(!has_compilation_errors_)
            {
                app_cache_.assemblies = assemblies;
                append_app_scriptable_component_types();

                // Same-named types in the engine and app assemblies are two
                // distinct .NET types - name-based lookups resolve app-first,
                // so make the shadowing visible instead of silent.
                auto engine_assembly = get_engine_assembly();
                for(const auto& type : app_cache_.scriptable_component_types)
                {
                    auto fullname = type.get_fullname();
                    if(engine_assembly.get_type(fullname).valid())
                    {
                        APPLOG_WARNING("Script type '{}' is defined in both the engine and the app scripts. "
                                       "The app version will be used; rename it to avoid ambiguity.",
                                       fullname);
                    }
                }
            }
        }
        catch(const dotnet::exception& e)
        {
            log_exception(e);
            result = false;
        }
    }

    append_engine_scriptable_component_types();
    ctx.get_cached<events>().on_script_library_loaded(ctx, "app");
    return result;
}

auto script_system::is_app_domain_loaded() const -> bool
{
    return app_domain_ != nullptr;
}

auto script_system::install_library(const std::string& library) -> fs::path
{
    const auto lib = fs::resolve_protocol(get_lib_compiled_key(library));
    const auto temp = fs::resolve_protocol(get_lib_temp_compiled_key(library));
    {
        std::lock_guard<std::mutex> lock(library_files_mutex);
        fs::error_code ec;
        bool is_replaced = true;
        if(fs::exists(temp, ec))
        {
            is_replaced = copy_compiled_lib(temp, lib);
            if(is_replaced)
            {
                std::lock_guard<std::mutex> installs_lock(container_mutex);
                ++library_installs[library];
            }
            else
            {
                APPLOG_WARNING("The new build of the {} scripts could not replace the old one, which stays in use.",
                               library);
            }
        }
        if(is_replaced)
        {
            install_plugins(temp, lib);
        }
    }
    reloads_pending_.erase(library);
    return lib;
}

auto script_system::get_plugin_folder(const fs::path& lib) -> fs::path
{
    const auto name = lib.filename().string();
    return lib.parent_path() / (name.substr(0, name.rfind(LIBRARY_FILE_SUFFIX)) + "-plugins");
}

auto script_system::get_native_plugin_folder(const fs::path& lib) -> fs::path
{
    return get_plugin_folder(lib) / "native";
}

auto script_system::is_plugin_file(const fs::path& lib, const fs::path& file) -> bool
{
    if(!ex::is_format<plugin_library>(file.extension().generic_string()))
    {
        return false;
    }
    const auto native_folder = get_native_plugin_folder(lib);
    const auto folder = file.parent_path();
    const auto plugin_folder = folder.filename() == native_folder.filename() ? folder.parent_path() : folder;
    return plugin_folder.filename() == native_folder.parent_path().filename();
}

void script_system::add_plugin_search_paths(const dotnet::domain& domain, const fs::path& lib)
{
#if !DOTNETPP_BACKEND_MONO
    fs::error_code ec;
    for(const auto& folder : {get_plugin_folder(lib), get_native_plugin_folder(lib)})
    {
        if(fs::is_directory(folder, ec))
        {
            domain.add_search_path(folder.string());
        }
    }
#endif
}

auto script_system::load_library(const dotnet::domain& domain, const fs::path& lib) -> std::vector<dotnet::assembly>
{
    add_plugin_search_paths(domain, lib);
    load_plugins(domain, lib);
    std::vector<dotnet::assembly> assemblies;
    for(const auto& file : get_library_files(lib))
    {
        assemblies.push_back(domain.get_assembly(file.string()));
    }
    return assemblies;
}

void script_system::set_command_library(const std::string& library, std::vector<dotnet::assembly> assemblies)
{
    if(assemblies.empty())
    {
        command_libraries_.erase(library);
    }
    else
    {
        command_libraries_[library] = std::move(assemblies);
    }
    ++libraries_version_;
}

auto script_system::get_addable_script_component_types(const dotnet::assembly& assembly) const -> std::vector<dotnet::type>
{
    auto types = assembly.get_types_derived_from(get_scriptable_component_base_type());
    // An abstract base (a framework's controller) cannot be added to an entity.
    types.erase(std::remove_if(types.begin(),
                               types.end(),
                               [](const auto& type)
                               {
                                   return type.is_abstract();
                               }),
                types.end());
    return types;
}

void script_system::append_app_scriptable_component_types()
{
    auto& types = app_cache_.scriptable_component_types;
    std::set<std::string> names;
    for(const auto& assembly : app_cache_.assemblies)
    {
        for(const auto& type : get_addable_script_component_types(assembly))
        {
            const auto fullname = type.get_fullname();
            if(names.insert(fullname).second)
            {
                types.push_back(type);
                continue;
            }
            APPLOG_WARNING("Two script libraries of the project have a script component named '{}'. An entity can take "
                           "only the first one. Rename one of them.",
                           fullname);
        }
    }
}

void script_system::append_engine_scriptable_component_types()
{
    if(!domain_)
    {
        return;
    }
    auto& types = app_cache_.scriptable_component_types;
    try
    {
        for(const auto& type : get_addable_script_component_types(get_engine_assembly()))
        {
            // An app type of the same name shadows the engine's (get_type_by_fullname resolves app-first).
            const auto fullname = type.get_fullname();
            const bool is_shadowed = std::any_of(types.begin(),
                                                 types.end(),
                                                 [&](const auto& listed)
                                                 {
                                                     return listed.get_fullname() == fullname;
                                                 });
            if(!is_shadowed)
            {
                types.push_back(type);
            }
        }
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
}

void script_system::unload_app_domain()
{
    APPLOG_TRACE_PERF_NAMED(std::chrono::milliseconds, "Unload App Domain");

    if(app_domain_ && ctx_)
    {
        ctx_->get_cached<events>().on_script_library_unloading(*ctx_, "app");
    }
    ++libraries_version_;
    commands_ = {};
    app_cache_ = {};
    forget_library_sources("app");
    forget_navigation_script_requests();

    if(app_domain_)
    {
        APPLOG_TRACE("-------------------------------------------------------------");
        APPLOG_TRACE("Unloading domain {} with version: {}", app_domain_->get_name(), app_domain_->get_version());
        APPLOG_TRACE("-------------------------------------------------------------");
    }
    app_domain_.reset();
    dotnet::domain::set_current_domain(domain_.get());
}

void script_system::on_create_component(entt::registry& r, entt::entity e)
{
}
void script_system::on_load_component(entt::registry& r, entt::entity e)
{

}
void script_system::on_destroy_component(entt::registry& r, entt::entity e)
{
    auto& comp = r.get<script_component>(e);
    comp.destroy();
}

void script_system::on_create_active_component(entt::registry& r, entt::entity e)
{
    if(auto comp = r.try_get<script_component>(e))
    {
        comp->enable();
    }
}
void script_system::on_destroy_active_component(entt::registry& r, entt::entity e)
{
    if(auto comp = r.try_get<script_component>(e))
    {
        comp->disable();
    }
}

void script_system::on_play_begin(hpp::span<const entt::handle> entities)
{
    APP_SCOPE_PERF("Script/On Play Begin");
    if(!app_domain_ || !domain_)
    {
        return;
    }
    try
    {
        create_call_ = call_progress::started;

        {
            APP_SCOPE_PERF("Script/On Play Begin Create");
            for(auto entity : entities)
            {
                if(auto comp = entity.try_get<script_component>())
                {
                    comp->create();
                }
            }
        }
        
        create_call_ = call_progress::finished;

        {
            APP_SCOPE_PERF("Script/On Play Begin Enable");
            for(auto entity : entities)
            {
                if(auto comp = entity.try_get<script_component>())
                {
                    if(entity.all_of<active_component>())
                    {
                        comp->enable();
                    }
                    else
                    {
                        comp->disable();
                    }
                }
            }
        }
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
}

void script_system::on_play_begin(entt::registry& entities)
{
    APP_SCOPE_PERF("Script/On Play Begin Scene");
    if(!app_domain_ || !domain_)
    {
        return;
    }
    try
    {
        create_call_ = call_progress::started;

        {
            APP_SCOPE_PERF("Script/On Play Begin Scene Create");
            entities.view<script_component>().each(
                [&](auto e, auto&& comp)
                {
                    comp.create();
                });
        }

        create_call_ = call_progress::finished;

        {
            APP_SCOPE_PERF("Script/On Play Begin Scene Enable");
            entities.view<script_component>().each(
                [&](auto e, auto&& comp)
                {
                    if(entities.all_of<active_component>(e))
                    {
                        comp.enable();
                    }
                    else
                    {
                        comp.disable();
                    }
                });
        }
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
}

void script_system::on_play_begin(rtti::context& ctx)
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    // A gizmo hook that threw outside play may draw once the game has set the script up.
    ++gizmo_epoch_;
    logged_gizmo_failures_.clear();

    if(!app_domain_ || !domain_)
    {
        return;
    }

    auto& ec = ctx.get_cached<ecs>();
    auto& scn = ec.get_scene();
    auto& registry = *scn.registry;

    registry.on_construct<script_component>().connect<&on_create_component>();
    registry.on_destroy<script_component>().connect<&on_destroy_component>();
    on_load<script_component>(registry).connect<&on_load_component>();

    registry.on_construct<active_component>().connect<&on_create_active_component>();
    registry.on_destroy<active_component>().connect<&on_destroy_active_component>();

    // Before any script is created: awaited script code resumes in the frame loop from here on.
    invoke_play_hook(cache_.begin_play_invoker);

    // The play clock starts at zero before any script is created, so OnCreate does not read the
    // previous session's time.
    elapsed_time_ = {};
    if(cache_.begin_frame_invoker.valid())
    {
        try
        {
            cache_.begin_frame_invoker(make_frame_update_data(ctx, elapsed_time_, {}));
        }
        catch(const dotnet::exception& e)
        {
            log_exception(e);
        }
    }

    on_play_begin(registry);
}

void script_system::on_play_end(rtti::context& ctx)
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    auto& ec = ctx.get_cached<ecs>();
    auto& scn = ec.get_scene();
    auto& registry = *scn.registry;

    // First, while the scene is whole: pending awaits end cancelled here (their catch and finally blocks run), and
    // no awaited script code resumes into the session's teardown.
    invoke_play_hook(cache_.end_play_invoker);

    seq::scope::stop_all("script");
    scene_loads_.clear();

    // A shared material a script changed is the project's asset: it gets its values back with the scene.
    restore_shared_material_edits();

    // try
    // {
    //     registry.view<script_component>().each(
    //         [&](auto e, auto&& comp)
    //         {
    //             comp.destroy();
    //         });
    // }
    // catch(const dotnet::exception& e)
    // {
    //     log_exception(e);
    // }

    registry.on_construct<active_component>().disconnect<&on_create_active_component>();
    registry.on_destroy<active_component>().disconnect<&on_destroy_active_component>();

    registry.on_construct<script_component>().disconnect<&on_create_component>();
    registry.on_destroy<script_component>().disconnect<&on_destroy_component>();
    on_load<script_component>(registry).disconnect<&on_load_component>();

    elapsed_time_ = {};
}

void script_system::on_pause(rtti::context& ctx)
{
}

void script_system::on_app_enter_background(rtti::context& ctx)
{
    invoke_application_pause(ctx, true);
}

void script_system::on_app_enter_foreground(rtti::context& ctx)
{
    invoke_application_pause(ctx, false);
}

void script_system::invoke_application_pause(rtti::context& ctx, bool paused)
{
    auto& play = ctx.get_cached<play_mode>();
    if(!app_domain_ || !domain_ || !play.is_simulation_running() || !cache_.application_pause_invoker.valid())
    {
        return;
    }
    try
    {
        cache_.application_pause_invoker(paused ? 1 : 0);
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
}

void script_system::on_resume(rtti::context& ctx)
{
}

void script_system::on_frame_begin(rtti::context& ctx, const frame_times& times)
{
    // In edit mode too, where gizmo hooks and menu commands run script code.
    update_script_profiling();

    // Before every system that runs scripts: the physics steps, which run FixedUpdate, the collision callbacks and
    // the fixed-update waits, come before the scripts' update. A frame that starts play sets the time in
    // on_play_begin instead.
    auto& play = ctx.get_cached<play_mode>();
    if(!app_domain_ || !domain_ || !play.is_simulation_running() || !cache_.begin_frame_invoker.valid())
    {
        return;
    }
    try
    {
        cache_.begin_frame_invoker(
            make_frame_update_data(ctx, elapsed_time_, get_script_frame_times(play, times)));
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
}

void script_system::on_frame_update(rtti::context& ctx, const frame_times& times)
{
    APP_SCOPE_PERF("Script/System Update");

    auto& play = ctx.get_cached<play_mode>();
    // Polls on real time, so a time scale of 0 does not stop it. While playing, only registered libraries build:
    // loading the engine's or the game's would reload the scenes.
    check_for_recompile(ctx, times.real, true, play.is_active());

    is_updating_ = true;

    try
    {
        if(!app_domain_ || !domain_)
        {
            return;
        }

        auto& ec = ctx.get_cached<ecs>();
        auto& scn = ec.get_scene();
        auto& registry = *scn.registry;

        // Time already holds this frame's values (on_frame_begin), for the scripts created or started below.
        const frame_times script_times = get_script_frame_times(play, times);

        registry.view<script_component>().each(
            [&](auto e, auto&& comp)
            {
                comp.process_pending_deletions();

                if(play.is_simulation_running() && registry.all_of<active_component>(e))
                {
                    comp.start();
                }
            });

        if(runs_scripts_of(ctx, scn) && !play.is_simulation_paused())
        {
            dispatch_animation_events(scn);
            dispatch_particle_events(scn);
        }

        if(play.is_simulation_running() && !play.is_simulation_paused() && cache_.update_invoker.valid())
        {
            {
                APP_SCOPE_PERF("Script/System Update Managed");
                // Read after the starts and event callbacks above, which may set the time scale and the fixed step.
                cache_.update_invoker(make_frame_update_data(ctx, elapsed_time_, script_times));
            }

            elapsed_time_ += script_times.scaled;
        }
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
    is_updating_ = false;
}

namespace
{
using managed_particle_event = dotnetpp_backend::managed_interface::particle_event;
// ParticleEvent in ParticleEmitterComponent.cs has this layout: the events cross as its bytes.
static_assert(sizeof(managed_particle_event) == 19 * sizeof(float), "ParticleEvent is 19 floats, ints and ids of 4 bytes");

/// @p event as scripts read it: its color as a picker (sRGB) color, like the one a burst takes.
auto to_managed_particle_event(const ps_soa::particle_event& event) -> managed_particle_event
{
    using converter = dotnet::managed_interface::converter;
    using managed_vector = dotnetpp_backend::managed_interface::vector3;
    const math::vec4 color = math::clamp(event.color, math::vec4(0.0f), math::vec4(1.0f));
    managed_particle_event managed;
    managed.type = int32_t(event.type);
    managed.position = converter::convert<math::vec3, managed_vector>(event.position);
    managed.velocity = converter::convert<math::vec3, managed_vector>(event.velocity);
    managed.normal = converter::convert<math::vec3, managed_vector>(event.normal);
    managed.surface_point = converter::convert<math::vec3, managed_vector>(event.surface_point);
    managed.color = converter::convert<math::color, dotnetpp_backend::managed_interface::color>(
        math::color(color.r, color.g, color.b, color.a).to_srgb());
    managed.size = event.size;
    // Scripts read entity 0 as none.
    managed.entity = event.entity == ps_soa::no_particle_entity ? entt::entity(0) : entt::entity(event.entity);
    return managed;
}

/// The events of @p events of the kinds in @p kinds (ps_soa::particle_event_type bits), as scripts read them.
auto to_managed_particle_events(const std::vector<ps_soa::particle_event>& events, uint32_t kinds)
    -> std::vector<managed_particle_event>
{
    std::vector<managed_particle_event> managed;
    for(const auto& event : events)
    {
        if((uint32_t(event.type) & kinds) != 0u)
        {
            managed.push_back(to_managed_particle_event(event));
        }
    }
    return managed;
}

/// A collision with a collider, and the entity whose scripts are told of it.
struct particle_hit
{
    entt::entity receiver = entt::null;
    managed_particle_event event;
};

/// The collisions of @p events with a collider whose entity, or its nearest ancestor, has scripts: the ones each
/// receiver is told of together, in the order they came.
auto find_particle_hits(entt::registry& registry, const std::vector<ps_soa::particle_event>& events) -> std::vector<particle_hit>
{
    std::vector<particle_hit> hits;
    // Collisions in a row often name one collider: its receiver is looked up once.
    entt::entity touched = entt::null;
    entt::entity receiver = entt::null;
    for(const auto& event : events)
    {
        if(event.type != ps_soa::particle_event_type::collision || event.entity == ps_soa::no_particle_entity)
        {
            continue;
        }
        const auto entity = entt::entity(event.entity);
        if(entity != touched)
        {
            touched = entity;
            // The collider's entity may have gone since the particle's path was swept.
            const entt::handle found = registry.valid(entity) ? find_script_receiver(entt::handle(registry, entity))
                                                              : entt::handle{};
            receiver = found ? found.entity() : entt::entity(entt::null);
        }
        if(receiver != entt::null)
        {
            hits.push_back({receiver, to_managed_particle_event(event)});
        }
    }
    std::stable_sort(hits.begin(),
                     hits.end(),
                     [](const particle_hit& a, const particle_hit& b)
                     {
                         return entt::to_integral(a.receiver) < entt::to_integral(b.receiver);
                     });
    return hits;
}

/// The scripts of @p receiver, looked up again for each call: one before it may have removed them or its entity.
auto get_receiving_scripts(entt::handle receiver) -> script_component*
{
    return receiver.valid() ? receiver.try_get<script_component>() : nullptr;
}

/// Tells each receiver of @p hits of the particles of the emitter on entity @p emitter that touched its colliders,
/// in one call. @p hits holds the ones of each receiver together.
void send_particle_hits(entt::registry& registry, entt::entity emitter, const std::vector<particle_hit>& hits)
{
    std::vector<managed_particle_event> of_receiver;
    for(size_t first = 0; first < hits.size();)
    {
        const entt::entity receiver = hits[first].receiver;
        of_receiver.clear();
        for(; first < hits.size() && hits[first].receiver == receiver; ++first)
        {
            of_receiver.push_back(hits[first].event);
        }
        if(auto* scripts = get_receiving_scripts(entt::handle(registry, receiver)))
        {
            scripts->on_particle_hits(emitter, of_receiver);
        }
    }
}
} // namespace

void script_system::dispatch_particle_events(scene& scn)
{
    APP_SCOPE_PERF("Script/Particle Events");
    if(!cache_.on_particle_events_method.valid() || !cache_.on_particle_hits_method.valid())
    {
        return;
    }
    auto& registry = *scn.registry;
    // Taken out first: a handler may change an emitter, or destroy its entity.
    std::vector<particle_script_events> batches;
    engine::context().get_cached<particle_system>().take_script_events(batches);
    for(const auto& batch : batches)
    {
        const auto own_events = to_managed_particle_events(batch.events, batch.sent_kinds);
        // An emitter whose entity is gone has no scripts to tell; the entities its particles touched still hear.
        const entt::handle receiver = !own_events.empty() && registry.valid(batch.emitter)
                                          ? find_script_receiver(entt::handle(registry, batch.emitter))
                                          : entt::handle{};
        if(receiver)
        {
            receiver.get<script_component>().on_particle_events(batch.emitter, own_events);
        }
        if(batch.notifies_hit_entities)
        {
            send_particle_hits(registry, batch.emitter, find_particle_hits(registry, batch.events));
        }
    }
}

namespace
{
/// Tells the scripts that answer for the animated entity @p animated what it did this frame: the states its controller
/// entered and left, the events its clips crossed, then its root motion.
void send_animation_news(entt::handle animated)
{
    // Taken out first: a handler may change what the player plays, or destroy the entity.
    auto& animation = animated.get<animation_component>();
    const auto states = animation.take_state_events();
    const auto events = animation.get_player().get_fired_events();
    animation.get_player().clear_fired_events();
    const auto root_motion = animation.take_root_motion();
    const entt::handle receiver = find_script_receiver(animated);

    for(const auto& event : states)
    {
        if(auto* scripts = get_receiving_scripts(receiver))
        {
            scripts->on_animation_state(animated, event);
        }
    }
    for(const auto& hit : events)
    {
        if(auto* scripts = get_receiving_scripts(receiver))
        {
            scripts->on_animation_event(hit);
        }
    }
    auto* scripts = root_motion ? get_receiving_scripts(receiver) : nullptr;
    if(scripts != nullptr)
    {
        scripts->on_root_motion(animated, *root_motion);
    }
}
} // namespace

void script_system::dispatch_animation_events(scene& scn)
{
    APP_SCOPE_PERF("Script/Animation Events");
    if(!cache_.on_animation_event_method.valid())
    {
        return;
    }

    auto& registry = *scn.registry;
    std::vector<entt::entity> sources;
    registry.view<animation_component>().each(
        [&](auto e, auto&& comp)
        {
            if(comp.has_script_events())
            {
                sources.push_back(e);
            }
        });

    for(const auto source : sources)
    {
        const entt::handle animated(registry, source);
        if(animated.valid() && animated.all_of<animation_component>())
        {
            send_animation_news(animated);
        }
    }
}

void script_system::on_frame_fixed_update(rtti::context& ctx, delta_t dt)
{
    APP_SCOPE_PERF("Script/System Fixed Update");

    auto& play = ctx.get_cached<play_mode>();

    try
    {
        if(!app_domain_ || !domain_)
        {
            return;
        }

        auto& ec = ctx.get_cached<ecs>();
        auto& scn = ec.get_scene();
        auto& registry = *scn.registry;

        registry.view<script_component>().each(
            [&](auto e, auto&& comp)
            {
                comp.process_pending_deletions();
            });

        if(play.is_simulation_running() && play.frames_running() > 0 && dt > delta_t::zero() &&
           cache_.fixed_update_invoker.valid())
        {
            fixed_update_data data;
            data.fixed_delta_time = dt.count();

            {
                APP_SCOPE_PERF("Script/System Fixed Update Managed");
                cache_.fixed_update_invoker(data);
            }
        }
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
}

void script_system::on_frame_late_update(rtti::context& ctx, const frame_times& times)
{
    {
        APP_SCOPE_PERF("Script/System Late Update");

        auto& play = ctx.get_cached<play_mode>();
    
        try
        {
            if(!app_domain_ || !domain_)
            {
                return;
            }
    
            auto& ec = ctx.get_cached<ecs>();
            auto& scn = ec.get_scene();
            auto& registry = *scn.registry;
    
            // Gated like Update, not on game time: scale 0 stops the game, not its frames, and scripts draw here.
            if(play.is_simulation_running() && play.frames_running() > 0 && !play.is_simulation_paused() &&
               cache_.late_update_invoker.valid())
            {
                APP_SCOPE_PERF("Script/System Late Update Managed");
                cache_.late_update_invoker();
            }
        }
        catch(const dotnet::exception& e)
        {
            log_exception(e);
        }

    }
}

auto script_system::get_all_scriptable_components() const -> const std::vector<dotnet::type>&
{
    return app_cache_.scriptable_component_types;
}

auto script_system::get_scriptable_component_base_type() const -> dotnet::type
{
    return cache_.script_component_type;
}

auto script_system::get_engine_assembly() const -> dotnet::assembly
{
    auto engine_script_lib = fs::resolve_protocol(get_lib_compiled_key("engine"));
    return domain_->get_assembly(engine_script_lib.string());
}

namespace
{
/// One argument as ScriptComponent.internal_n2m_invoke decodes it; numbers for a vector cross as
/// comma-separated text.
auto encode_script_argument(const script_system::script_argument& argument) -> std::string
{
    using namespace script_value_encoding;
    return std::visit(
        [](const auto& value) -> std::string
        {
            using value_t = std::decay_t<decltype(value)>;
            if constexpr(std::is_same_v<value_t, bool>)
            {
                return std::string(1, VALUE_BOOL) + (value ? "1" : "0");
            }
            else if constexpr(std::is_same_v<value_t, int64_t>)
            {
                return VALUE_INTEGER + std::to_string(value);
            }
            else if constexpr(std::is_same_v<value_t, double>)
            {
                return VALUE_NUMBER + fmt::format("{}", value);
            }
            else if constexpr(std::is_same_v<value_t, std::string>)
            {
                return VALUE_STRING + value;
            }
            else
            {
                std::string text(1, VALUE_STRING);
                for(size_t i = 0; i < value.size(); ++i)
                {
                    text += (i > 0 ? "," : "") + fmt::format("{}", value[i]);
                }
                return text;
            }
        },
        argument);
}

/// The XML documentation files of the engine and game script libraries and of @p more_libraries,
/// ';'-separated. A library that was never built simply has no file; the index skips it.
auto get_api_doc_paths(const std::vector<std::string>& more_libraries = {}) -> std::string
{
    std::vector<std::string> libraries{"engine", "app"};
    libraries.insert(libraries.end(), more_libraries.begin(), more_libraries.end());
    std::string paths;
    for(const auto& library : libraries)
    {
        for(auto& doc : script_system::get_library_files(fs::resolve_protocol(script_system::get_lib_compiled_key(library))))
        {
            doc.replace_extension(".xml");
            paths += (paths.empty() ? "" : ";") + doc.string();
        }
    }
    return paths;
}

/// Calls a static method of the managed API index (Unravel.Core.ApiIndex).
template<typename Signature, typename... Args>
auto invoke_api_index(const dotnet::assembly& assembly, const std::string& method_name, Args&&... args) -> std::string
{
    try
    {
        auto type = assembly.get_type("Unravel.Core", "ApiIndex");
        auto method = type.get_method(method_name, sizeof...(Args));
        auto invoker = dotnet::make_method_invoker<Signature>(method);
        return invoker(std::forward<Args>(args)...);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_exception(e);
        return std::string("The API index failed: ") + e.what();
    }
}
} // namespace

auto script_system::search_api(const std::string& query, int limit) const -> std::string
{
    if(!domain_)
    {
        return "Scripting is not loaded.";
    }
    return invoke_api_index<std::string(std::string, int, std::string)>(get_engine_assembly(),
                                                                        "internal_n2m_search",
                                                                        query,
                                                                        limit,
                                                                        get_api_doc_paths());
}

auto script_system::describe_api_type(const std::string& type_name) const -> std::string
{
    if(!domain_)
    {
        return "Scripting is not loaded.";
    }
    return invoke_api_index<std::string(std::string, std::string)>(get_engine_assembly(),
                                                                   "internal_n2m_describe_type",
                                                                   type_name,
                                                                   get_api_doc_paths());
}

auto script_system::describe_ui_models(entt::entity owner, const std::string& model, int max_depth, int max_items) const
    -> std::string
{
    if(!domain_ || !cache_.ui_model_describe_invoker.valid())
    {
        return "null";
    }
    try
    {
        auto invoker = cache_.ui_model_describe_invoker;
        return invoker(owner, model, max_depth, max_items);
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
        return R"({"error":)" + string_utils::make_json_string(std::string("Reading the models failed: ") + e.what()) + "}";
    }
}

auto script_system::invoke_script_method(const dotnet::object& script,
                                         const std::string& method,
                                         const std::vector<script_argument>& arguments) const -> std::string
{
    if(!domain_ || !cache_.invoke_method.valid())
    {
        return R"({"error":"Scripting is not loaded"})";
    }
    std::string encoded;
    for(const auto& argument : arguments)
    {
        if(!encoded.empty())
        {
            encoded += script_value_encoding::VALUE_SEPARATOR;
        }
        encoded += encode_script_argument(argument);
    }
    try
    {
        auto invoker = dotnet::make_method_invoker<std::string(std::string, std::string)>(cache_.invoke_method);
        return invoker(script, method, encoded);
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
        return R"({"error":)" + string_utils::make_json_string(std::string("The call failed: ") + e.what()) + "}";
    }
}

namespace
{
/// Runs a gizmo pass of a debug draw list over @p scn while it lives, with @p scn as the scene scripts reach.
struct script_gizmo_pass_guard
{
    debug_draw_list& list;
    scene*& script_scene;

    script_gizmo_pass_guard(debug_draw_list& draws, scene*& gizmo_scene, scene& scn)
        : list(draws)
        , script_scene(gizmo_scene)
    {
        list.begin_gizmo_pass(&scn);
        script_scene = &scn;
    }
    ~script_gizmo_pass_guard()
    {
        script_scene = nullptr;
        list.end_gizmo_pass();
    }
    script_gizmo_pass_guard(const script_gizmo_pass_guard&) = delete;
    auto operator=(const script_gizmo_pass_guard&) -> script_gizmo_pass_guard& = delete;
};

/// The C# name of a gizmo hook.
auto get_gizmo_hook_name(int hook) -> const char*
{
    return hook == script_system::script_hook::draw_gizmos_selected ? "OnDrawGizmosSelected" : "OnDrawGizmos";
}
} // namespace

void script_system::draw_gizmos(scene& scn, const gizmo_draw_request& request)
{
    auto& draws = engine::context().get_cached<rendering_system>().get_debug_draws();
    const bool can_call = draws.is_enabled() && cache_.draw_gizmos_invoker.valid() && scn.registry;
    if(!can_call || (!request.all_objects && !request.selected_objects))
    {
        draws.clear(debug_draw_source::gizmo);
        return;
    }
    APP_SCOPE_PERF("Script/Draw Gizmos");
    if(request.edit_revision != gizmo_edit_revision_)
    {
        gizmo_edit_revision_ = request.edit_revision;
        ++gizmo_epoch_;
    }

    const script_gizmo_pass_guard pass(draws, script_scene_, scn);
    auto& registry = *scn.registry;
    if(request.all_objects)
    {
        gizmo_entities_.clear();
        for(const auto entity : registry.view<script_component, active_component>())
        {
            gizmo_entities_.push_back(entity);
        }
        call_gizmo_hook(registry, script_hook::draw_gizmos);
    }
    if(request.selected_objects)
    {
        gizmo_entities_.assign(request.selected.begin(), request.selected.end());
        call_gizmo_hook(registry, script_hook::draw_gizmos_selected);
    }
}

void script_system::call_gizmo_hook(entt::registry& registry, int hook)
{
    // A hook may create or destroy entities, so each entity is checked again right before its call.
    for(const auto entity : gizmo_entities_)
    {
        if(!registry.valid(entity) || !registry.all_of<active_component>(entity))
        {
            continue;
        }
        if(const auto* comp = registry.try_get<script_component>(entity))
        {
            draw_script_gizmos(*comp, hook);
        }
    }
}

void script_system::draw_script_gizmos(const script_component& comp, int hook)
{
    const auto& scripts = comp.get_script_components();
    // Read by index: a hook that adds or removes scripts changes the list.
    for(size_t index = 0; index < scripts.size(); ++index)
    {
        const auto script = scripts[index];
        if(!script.state || !script.pinned || script.is_marked_for_destroy() || script.is_disabled())
        {
            continue;
        }
        auto& state = *script.state;
        const auto obj = script.pinned->get_object();
        if((get_script_hooks(script) & hook) == 0)
        {
            continue;
        }
        if(state.gizmo_failure_epoch != gizmo_epoch_)
        {
            state.failed_gizmo_hooks = 0;
        }
        if((state.failed_gizmo_hooks & hook) != 0)
        {
            continue;
        }
        try
        {
            cache_.draw_gizmos_invoker(obj, hook == script_hook::draw_gizmos_selected ? 1 : 0);
        }
        catch(const dotnet::exception& e)
        {
            state.failed_gizmo_hooks |= hook;
            state.gizmo_failure_epoch = gizmo_epoch_;
            log_gizmo_failure(obj, hook, e);
        }
    }
}

void script_system::log_gizmo_failure(const dotnet::object& script, int hook, const dotnet::exception& e)
{
    // The text names the script's type and line: the instances of one type that fail alike log once.
    if(!logged_gizmo_failures_.insert(std::hash<std::string>{}(e.what())).second)
    {
        return;
    }
    const std::string hook_name = fmt::format("{}.{}", script.get_type().get_fullname(), get_gizmo_hook_name(hook));
    APPLOG_WARNING("{} threw, so its gizmos are not drawn until a scene is edited, play starts or the scripts reload.",
                   hook_name);
    log_exception(e, hook_name);
}

auto script_system::get_script_scene() const -> scene&
{
    return script_scene_ != nullptr ? *script_scene_ : engine::context().get_cached<ecs>().get_scene();
}

auto script_system::get_scene_loads() -> scene_load_queue&
{
    return scene_loads_;
}

namespace
{
/// The callback @p method overrides (a script_hook bit); 0 for any other method.
auto get_overridden_hook(const dotnet::method& method) -> int
{
    using script_hook = script_system::script_hook;
    struct hook_method
    {
        hpp::string_view name;
        /// The type of its one parameter; empty for a method without one.
        hpp::string_view parameter;
        int hook{};
    };
    static const std::array<hook_method, 10> hook_methods{{
        {"OnDrawGizmos", "", script_hook::draw_gizmos},
        {"OnDrawGizmosSelected", "", script_hook::draw_gizmos_selected},
        {"OnValidate", "", script_hook::validate},
        {"OnCollisionEnter", "Collision", script_hook::collision_enter},
        {"OnCollisionExit", "Collision", script_hook::collision_exit},
        {"OnSensorEnter", "Collision", script_hook::sensor_enter},
        {"OnSensorExit", "Collision", script_hook::sensor_exit},
        {"OnAnimationStateEnter", "AnimationStateEvent", script_hook::animation_state_enter},
        {"OnAnimationStateExit", "AnimationStateEvent", script_hook::animation_state_exit},
        {"OnRootMotion", "RootMotion", script_hook::root_motion},
    }};
    const std::string name = method.get_name();
    const auto found = std::find_if(hook_methods.begin(),
                                    hook_methods.end(),
                                    [&](const hook_method& candidate)
                                    {
                                        return candidate.name == name;
                                    });
    if(found == hook_methods.end() || method.is_static())
    {
        return 0;
    }
    const auto parameters = method.get_param_types();
    const bool is_override = found->parameter.empty()
                                 ? parameters.empty()
                                 : parameters.size() == 1 && parameters.front().get_name() == found->parameter;
    return is_override ? found->hook : 0;
}
} // namespace

auto script_system::runs_scripts_of(const rtti::context& ctx, const scene& scn) -> bool
{
    return ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_simulation_running() &&
           &ctx.get_cached<ecs>().get_scene() == &scn;
}

auto script_system::get_script_hooks(const script_component::script_object& script) const -> int
{
    if(!script.state || !script.pinned)
    {
        return 0;
    }
    int& hooks = script.state->hooks;
    if(hooks < 0)
    {
        hooks = get_script_hooks(script.pinned->get_object().get_type());
    }
    return hooks;
}

auto script_system::get_script_hooks(const dotnet::type& type) const -> int
{
    if(!type.valid() || !cache_.script_component_type.valid())
    {
        return 0;
    }
    const auto* handle = static_cast<const void*>(type.get_internal_ptr());
    const auto cached = script_hooks_by_type_.find(handle);
    if(cached != script_hooks_by_type_.end())
    {
        return cached->second;
    }
    int hooks = 0;
    try
    {
        // A hook counts where the type or one of its bases below ScriptComponent declares it: ScriptComponent's
        // own hooks do nothing.
        if(type.is_derived_from(cache_.script_component_type))
        {
            for(auto current = type; current.valid() && current != cache_.script_component_type;
                current = current.has_base_type() ? current.get_base_type() : dotnet::type{})
            {
                for(const auto& method : current.get_methods(false))
                {
                    hooks |= get_overridden_hook(method);
                }
            }
        }
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
    script_hooks_by_type_.emplace(handle, hooks);
    return hooks;
}

namespace
{
/// The tab-separated fields of one line of a command listing (ScriptCommands.internal_n2m_list).
auto split_script_command_fields(hpp::string_view line) -> std::vector<std::string>
{
    std::vector<std::string> fields;
    while(true)
    {
        const size_t tab = line.find('\t');
        fields.emplace_back(line.substr(0, tab));
        if(tab == hpp::string_view::npos)
        {
            return fields;
        }
        line.remove_prefix(tab + 1);
    }
}

/// The last segment of a menu item's path: the item's text.
auto get_script_menu_item_label(const std::string& path) -> std::string
{
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

/// What a listing line says of one command or warning, added to @p list.
struct script_command_listing
{
    /// The library the listing comes from, and a type of it for running its menu items.
    dotnet::assembly library;
    dotnet::type library_type;
    /// The script types an entity can take: a context menu command is listed under the one of its type and library.
    const std::vector<dotnet::type>* scriptable{};

    void add(hpp::string_view text, script_system::script_command_list& list) const
    {
        while(!text.empty())
        {
            const size_t line_end = std::min(text.find('\n'), text.size());
            const auto fields = split_script_command_fields(text.substr(0, line_end));
            text.remove_prefix(std::min(line_end + 1, text.size()));
            if(fields.size() == 2 && fields[0] == "warning")
            {
                list.warnings.push_back(fields[1]);
            }
            else if(fields.size() == 6 && fields[0] == "context_menu")
            {
                add_context_menu(fields, list);
            }
            else if(fields.size() == 6 && fields[0] == "field_menu")
            {
                add_field_menu(fields, list);
            }
            else if(fields.size() == 8 && fields[0] == "menu_item")
            {
                add_menu_item(fields, list);
            }
        }
    }

private:
    /// The script type named @p type_name in this listing's library; invalid when an entity cannot take it.
    auto find_script_type(const std::string& type_name) const -> dotnet::type
    {
        const auto found = std::find_if(scriptable->begin(),
                                        scriptable->end(),
                                        [&](const dotnet::type& type)
                                        {
                                            return type.get_fullname() == type_name;
                                        });
        // A type of this name from the other library (an app type shadowing an engine one) is not this command's.
        if(found == scriptable->end() || !library.get_type(type_name).equals(*found))
        {
            return {};
        }
        return *found;
    }

    void add_context_menu(const std::vector<std::string>& fields, script_system::script_command_list& list) const
    {
        const auto& type_name = fields[1];
        const auto type = find_script_type(type_name);
        if(!type.valid())
        {
            return;
        }
        script_system::script_command command;
        command.kind = script_system::script_command_kind::context_menu;
        command.type_name = type_name;
        command.method = fields[2];
        command.id = type_name + "." + command.method;
        command.label = fields[3];
        command.show_as_button = fields[4] == "1";
        command.summary = fields[5];
        command.type = type;
        list.commands.push_back(std::move(command));
    }

    /// A [ContextMenuItem]: "Type.Method", or "Type.member.Method" when another command has that id already.
    void add_field_menu(const std::vector<std::string>& fields, script_system::script_command_list& list) const
    {
        const auto& type_name = fields[1];
        const auto type = find_script_type(type_name);
        if(!type.valid())
        {
            return;
        }
        script_system::script_command command;
        command.kind = script_system::script_command_kind::context_menu;
        command.type_name = type_name;
        command.method = fields[2];
        command.label = fields[3];
        command.member = fields[4];
        command.summary = fields[5];
        command.type = type;
        command.id = type_name + "." + command.method;
        const bool is_id_taken = std::any_of(list.commands.begin(),
                                             list.commands.end(),
                                             [&](const script_system::script_command& other)
                                             {
                                                 return other.id == command.id;
                                             });
        if(is_id_taken)
        {
            command.id = type_name + "." + command.member + "." + command.method;
        }
        list.commands.push_back(std::move(command));
    }

    void add_menu_item(const std::vector<std::string>& fields, script_system::script_command_list& list) const
    {
        script_system::script_command command;
        command.kind = script_system::script_command_kind::menu_item;
        command.type_name = fields[1];
        command.reflection_type_name = fields[2];
        command.method = fields[3];
        command.id = command.type_name + "." + command.method;
        command.path = fields[4];
        command.label = get_script_menu_item_label(command.path);
        command.takes_selection = fields[5] == "1";
        command.priority = std::atoi(fields[6].c_str());
        command.summary = fields[7];
        command.type = library_type;
        list.commands.push_back(std::move(command));
    }
};

/// Makes @p scn the scene script code reaches while it lives (script_system::get_script_scene).
struct script_scene_scope
{
    scene*& script_scene;
    scene* previous{};

    script_scene_scope(scene*& current, scene& scn)
        : script_scene(current)
        , previous(current)
    {
        script_scene = &scn;
    }
    ~script_scene_scope()
    {
        script_scene = previous;
    }
    script_scene_scope(const script_scene_scope&) = delete;
    auto operator=(const script_scene_scope&) -> script_scene_scope& = delete;
};

/// Reads a run's answer, "result TAB <JSON>" or "refused TAB <message>", into @p run.
void read_script_command_answer(const std::string& answer, script_system::script_command_run& run)
{
    const auto fields = split_script_command_fields(answer);
    if(fields.size() == 2 && fields[0] == "result")
    {
        run.result = fields[1];
    }
    else if(fields.size() == 2 && fields[0] == "refused")
    {
        run.error = fields[1];
    }
    else
    {
        run.error = "The command's answer could not be read.";
    }
}

/// The error of a run that threw @p e: the exception and the script line it came from.
void read_script_command_exception(const std::string& command_id,
                                   const std::string& exception_name,
                                   const std::string& message,
                                   const dotnet::exception& e,
                                   script_system::script_command_run& run)
{
    const auto frame = dotnet::extract_relevant_stack_frame(e.what());
    run.error_file = frame.file_name;
    run.error_line = frame.line;
    const std::string where = frame.file_name.empty() ? "" : fmt::format(" at {}:{}", frame.file_name, frame.line);
    run.error = fmt::format("{} threw {}{}: {}", command_id, exception_name, where, message);
}
} // namespace

auto script_system::collect_script_commands() const -> script_command_list
{
    script_command_list list;
    if(!is_scripting_loaded() || !cache_.list_commands_invoker.valid())
    {
        return list;
    }
    APP_SCOPE_PERF("Script/Collect Commands");
    std::vector<std::string> command_library_names;
    for(const auto& [name, assemblies] : command_libraries_)
    {
        command_library_names.push_back(name);
    }
    const auto doc_paths = get_api_doc_paths(command_library_names);
    auto list_commands = cache_.list_commands_invoker;
    const auto add_library = [&](const dotnet::assembly& library, const dotnet::type& library_type)
    {
        try
        {
            const script_command_listing listing{library, library_type, &get_all_scriptable_components()};
            listing.add(list_commands(library_type, doc_paths), list);
        }
        catch(const dotnet::exception& e)
        {
            log_exception(e);
        }
    };
    // A library is reached through one of its types; an empty one has no commands.
    const auto add_library_of_types = [&](const dotnet::assembly& library)
    {
        try
        {
            const auto types = library.get_types();
            if(!types.empty())
            {
                add_library(library, types.front());
            }
        }
        catch(const dotnet::exception& e)
        {
            log_exception(e);
        }
    };
    for(const auto& library : app_cache_.assemblies)
    {
        add_library_of_types(library);
    }
    for(const auto& [name, assemblies] : command_libraries_)
    {
        for(const auto& library : assemblies)
        {
            add_library_of_types(library);
        }
    }
    add_library(get_engine_assembly(), cache_.script_component_type);
    return list;
}

auto script_system::get_script_commands() const -> const script_command_list&
{
    if(commands_version_ == libraries_version_)
    {
        return commands_;
    }
    commands_version_ = libraries_version_;
    commands_ = collect_script_commands();
    if(!is_scripting_loaded())
    {
        return commands_;
    }
    for(const auto& warning : commands_.warnings)
    {
        if(std::find(logged_command_warnings_.begin(), logged_command_warnings_.end(), warning) ==
           logged_command_warnings_.end())
        {
            APPLOG_WARNING("{}", warning);
        }
    }
    logged_command_warnings_ = commands_.warnings;
    return commands_;
}

auto script_system::run_script_command(const script_command& command,
                                       scene& scn,
                                       const dotnet::object& script,
                                       hpp::span<const entt::entity> selection) -> script_command_run
{
    script_command_run run;
    if(!is_scripting_loaded() || !cache_.run_command_invoker.valid() || !command.type.valid())
    {
        run.error = "Scripting is not loaded.";
        return run;
    }
    APP_SCOPE_PERF("Script/Run Command");
    const script_scene_scope scene_scope(script_scene_, scn);
    try
    {
        if(command.kind == script_command_kind::context_menu)
        {
            read_script_command_answer(cache_.run_command_invoker(script, command.method), run);
        }
        else
        {
            std::string ids;
            for(const auto entity : selection)
            {
                ids += fmt::format("{}{}", ids.empty() ? "" : ",", entt::to_integral(entity));
            }
            read_script_command_answer(
                cache_.run_menu_item_invoker(command.type, command.reflection_type_name, command.method, ids),
                run);
        }
    }
    catch(const dotnet::thunk_exception& e)
    {
        log_exception(e);
        read_script_command_exception(command.id, e.exception_typename(), e.message(), e, run);
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
        read_script_command_exception(command.id, "an exception", e.what(), e, run);
    }
    return run;
}

auto script_system::get_libraries_version() const -> uint64_t
{
    return libraries_version_;
}

auto script_system::is_scripting_loaded() const -> bool
{
    return domain_ != nullptr && cache_.script_component_type.valid();
}

namespace
{
/// Whether scripts are validated, so loads mark them; and the marks since validate_marked_scripts last looked.
std::atomic<bool> script_validation_enabled{false};
std::atomic<uint64_t> script_validation_marks{0};

} // namespace

auto script_system::find_owner_scene(const entt::handle& owner) -> scene*
{
    for(auto* scn : scene::get_all_scenes())
    {
        if(scn != nullptr && scn->registry && scn->registry.get() == owner.registry())
        {
            return scn;
        }
    }
    return nullptr;
}

void script_system::run_in_script_scene(scene& scn, const std::function<void()>& run)
{
    const script_scene_scope scene_scope(script_scene_, scn);
    run();
}

void script_system::set_validation_enabled(bool enabled)
{
    script_validation_enabled = enabled;
}

void script_system::mark_for_validation(const script_component::script_object& script)
{
    if(!script_validation_enabled || !script.state)
    {
        return;
    }
    script.state->needs_validation = true;
    ++script_validation_marks;
}

void script_system::validate_script(entt::handle owner, const script_component::script_object& script)
{
    if(!script.state || !script.pinned || !owner || !cache_.validate_invoker.valid())
    {
        return;
    }
    auto& state = *script.state;
    state.needs_validation = false;
    const auto obj = script.pinned->get_object();
    if(!obj.valid())
    {
        return;
    }
    if((get_script_hooks(script) & script_hook::validate) == 0)
    {
        return;
    }
    APP_SCOPE_PERF("Script/Validate");
    // The script's own entity is found in the scene it belongs to: an open prefab's script reaches the prefab.
    auto* scn = find_owner_scene(owner);
    hpp::optional<script_scene_scope> scene_scope;
    if(scn != nullptr)
    {
        scene_scope.emplace(script_scene_, *scn);
    }
    const auto type_name = obj.get_type().get_fullname();
    try
    {
        state.field_notes = read_field_notes(cache_.validate_invoker(obj), type_name);
    }
    catch(const dotnet::exception& e)
    {
        // A run that failed says nothing about the values: its warnings go with it.
        state.field_notes.clear();
        if(logged_validation_problems_.insert(std::hash<std::string>{}(e.what())).second)
        {
            APPLOG_WARNING("{}.OnValidate threw, so the values it keeps in range may be out of it until they change "
                           "again.",
                           type_name);
            log_script_exception(e, obj, owner);
        }
    }
}

auto script_system::read_field_notes(const std::string& answer, const std::string& type_name)
    -> std::vector<script_component::field_note>
{
    std::vector<script_component::field_note> notes;
    hpp::string_view rest(answer);
    while(!rest.empty())
    {
        const auto end = rest.find('\n');
        const auto line = rest.substr(0, end);
        rest = end == hpp::string_view::npos ? hpp::string_view{} : rest.substr(end + 1);
        const auto fields = split_script_command_fields(line);
        if(fields.size() != 3)
        {
            continue;
        }
        const bool is_member = fields[0] != "unknown";
        if(!is_member)
        {
            const auto problem = fmt::format("{}.OnValidate warned about {}, which is not a public field or property of "
                                             "the script, so the Inspector shows the warning above the script's fields "
                                             "instead of at a row.",
                                             type_name,
                                             fields[1]);
            if(logged_validation_problems_.insert(std::hash<std::string>{}(problem)).second)
            {
                APPLOG_WARNING("{}", problem);
            }
        }
        notes.push_back({fields[1], fields[2], is_member});
    }
    return notes;
}

void script_system::validate_marked_scripts()
{
    if(script_validation_marks.exchange(0) == 0 || !cache_.validate_invoker.valid())
    {
        return;
    }
    // What loads while the game runs is the game's own doing, which a deployed game does without OnValidate.
    if(engine::context().get_cached<play_mode>().current_phase() == play_mode::phase::running)
    {
        return;
    }
    APP_SCOPE_PERF("Script/Validate Loaded");
    // OnValidate may open a scene or make entities: the scenes and each scene's scripted entities are listed first.
    const auto scenes = scene::get_all_scenes();
    std::vector<entt::entity> entities;
    for(auto* scn : scenes)
    {
        if(scn == nullptr || !scn->registry)
        {
            continue;
        }
        auto& registry = *scn->registry;
        entities.clear();
        for(const auto entity : registry.view<script_component>())
        {
            entities.push_back(entity);
        }
        for(const auto entity : entities)
        {
            // The component is found again for each script: OnValidate may add or remove scripts and components.
            for(size_t index = 0;; ++index)
            {
                const auto* comp = registry.valid(entity) ? registry.try_get<script_component>(entity) : nullptr;
                if(comp == nullptr || index >= comp->get_script_components().size())
                {
                    break;
                }
                const auto script = comp->get_script_components()[index];
                if(script.state && script.state->needs_validation)
                {
                    validate_script(entt::handle(registry, entity), script);
                }
            }
        }
    }
}

auto script_system::get_type_by_fullname(const std::string& fullname) const -> dotnet::type
{
    // App types take precedence so user code shadows engine-provided types
    // (samples, templates) instead of silently binding to the engine copy.
    dotnet::type type;
    if(app_domain_)
    {
        type = app_domain_->get_type(fullname);
    }
    if(!type.valid() && domain_)
    {
        type = domain_->get_type(fullname);
    }

    return type;
}

auto script_system::get_type(const std::string& name_space, const std::string& name) const -> dotnet::type
{
    dotnet::type type;
    if(app_domain_)
    {
        type = app_domain_->get_type(name_space, name);
    }
    if(!type.valid() && domain_)
    {
        type = domain_->get_type(name_space, name);
    }
    return type;
}

namespace
{
/// C# attribute that names a script class's source file (see ScriptComponent.cs).
constexpr const char* SCRIPT_SOURCE_FILE_ATTRIBUTE = "Unravel.Core.ScriptSourceFileAttribute";

/// The source file a type's ScriptSourceFile attribute records, or empty.
auto get_attributed_source_file(const dotnet::type& type) -> fs::path
{
    for(const auto& attribute : type.get_attributes())
    {
        if(attribute.get_type().get_fullname() == SCRIPT_SOURCE_FILE_ATTRIBUTE)
        {
            auto invoker = dotnet::make_property_invoker<std::string>(attribute.get_type(), "Path");
            return invoker.get_value(attribute);
        }
    }
    return {};
}

/// Parses ScriptSources.internal_n2m_read's listing: one "full name TAB path" per line.
auto parse_source_listing(hpp::string_view listing) -> std::unordered_map<std::string, fs::path>
{
    std::unordered_map<std::string, fs::path> files;
    while(!listing.empty())
    {
        const size_t line_end = std::min(listing.find('\n'), listing.size());
        const hpp::string_view line = listing.substr(0, line_end);
        listing.remove_prefix(std::min(line_end + 1, listing.size()));
        const size_t tab = line.find('\t');
        if(tab != hpp::string_view::npos)
        {
            files.emplace(std::string(line.substr(0, tab)), fs::path(std::string(line.substr(tab + 1))));
        }
    }
    return files;
}

/// The one script named @p name, or empty when none is, or several are (in different folders).
auto find_only_script_named(const std::vector<fs::path>& scripts, const std::string& name) -> fs::path
{
    const auto is_named = [&](const fs::path& script)
    {
        return script.stem().string() == name;
    };
    const auto found = std::find_if(scripts.begin(), scripts.end(), is_named);
    if(found == scripts.end() || std::find_if(std::next(found), scripts.end(), is_named) != scripts.end())
    {
        return {};
    }
    return *found;
}
} // namespace

auto script_system::get_script_source_file(const dotnet::type& type) const -> fs::path
{
    if(!type.valid())
    {
        return {};
    }
    const auto* handle = static_cast<const void*>(type.get_internal_ptr());
    const auto cached = source_files_by_type_.find(handle);
    if(cached != source_files_by_type_.end())
    {
        return cached->second;
    }
    fs::path file;
    try
    {
        file = get_attributed_source_file(type);
        auto* sources = file.empty() ? find_library_sources(type) : nullptr;
        if(sources)
        {
            read_library_symbols(*sources);
            const auto by_symbols = sources->files_by_type.find(type.get_fullname());
            file = by_symbols != sources->files_by_type.end() ? by_symbols->second
                                                              : find_only_script_named(sources->scripts, type.get_name());
        }
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
    source_files_by_type_.emplace(handle, file);
    return file;
}

void script_system::gather_library_sources(rtti::context& ctx, const std::string& protocol)
{
    library_sources sources;
    sources.files = get_library_files(fs::resolve_protocol(get_lib_compiled_key(protocol)));
    for(const auto& key : get_library_scripts(ctx.get_cached<asset_manager>(), protocol))
    {
        sources.scripts.emplace_back(fs::resolve_protocol(key));
    }
    library_sources_[protocol] = std::move(sources);
    source_files_by_type_.clear();
}

void script_system::forget_library_sources(const std::string& protocol)
{
    library_sources_.erase(protocol);
    source_files_by_type_.clear();
    script_hooks_by_type_.clear();
    logged_gizmo_failures_.clear();
    logged_validation_problems_.clear();
}

auto script_system::find_library_sources(const dotnet::type& type) const -> library_sources*
{
    // The engine and the app library can both have a type of this name: the type is the one of
    // the library that resolves the name to it.
    const auto fullname = type.get_fullname();
    const auto app = library_sources_.find("app");
    if(app != library_sources_.end())
    {
        for(const auto& file : app->second.files)
        {
            if(app_domain_->get_assembly(file.string()).get_type(fullname).equals(type))
            {
                return &app->second;
            }
        }
    }
    const auto engine = library_sources_.find("engine");
    if(engine != library_sources_.end() && get_engine_assembly().get_type(fullname).equals(type))
    {
        return &engine->second;
    }
    return nullptr;
}

void script_system::read_library_symbols(library_sources& sources) const
{
    if(sources.are_symbols_read)
    {
        return;
    }
    sources.are_symbols_read = true;
    auto type = get_engine_assembly().get_type("Unravel.Core", "ScriptSources");
    auto invoker = dotnet::make_method_invoker<std::string(std::string)>(type.get_method("internal_n2m_read", 1));
    for(const auto& file : sources.files)
    {
        sources.files_by_type.merge(parse_source_listing(invoker(file.string())));
    }
}

auto script_system::is_create_called() const -> bool
{
    return create_call_ == call_progress::finished;
}
auto script_system::is_update_called() const -> bool
{
    return is_updating_;
}

auto script_system::is_debugger_attached() -> bool
{
    return dotnet::is_debugger_attached();
}

void script_system::check_for_recompile(rtti::context& ctx, delta_t dt, bool emit_callback, bool game_libraries_wait)
{
    time_since_last_check_ += dt;

    if(time_since_last_check_ >= check_interval || needs_recompile == recompile_command::compile_now)
    {
        time_since_last_check_ = {};

        recompile_command should_recompile = needs_recompile.exchange(recompile_command::none);

        if(should_recompile != recompile_command::none)
        {
            const auto container = take_queued_script_libraries(game_libraries_wait);

            for(const auto& protocol : container)
            {
                if(is_compiling(protocol))
                {
                    // The running build may have read the sources before this change: its reload
                    // is dropped and the library builds once more after it ends, instead of
                    // queueing builds behind it.
                    ++build_versions_[protocol];
                    set_needs_recompile(protocol);
                    continue;
                }
                if(emit_callback && is_waiting_for_sources(ctx, protocol))
                {
                    // Checked again on the next schedule; the files still arriving queue this build anyway.
                    set_needs_recompile(protocol);
                    continue;
                }
                if(is_waiting_for_references(protocol, container))
                {
                    // Built against what its references' builds produce, once they have run.
                    set_needs_recompile(protocol);
                    continue;
                }
                source_waits_.erase(protocol);

                const auto version = ++build_versions_[protocol];
                auto job = create_compilation_job(ctx, protocol, get_script_debug_mode())
                               .then(tpp::this_thread::get_id(),
                                     [this, &ctx, protocol, emit_callback, version](auto f)
                                     {
                                         if(!emit_callback)
                                         {
                                             return;
                                         }
                                         auto& play = ctx.get_cached<play_mode>();
                                         auto& ev = ctx.get_cached<events>();
                                         if(is_scene_script_library(protocol) && play.is_simulation_running())
                                         {
                                             return;
                                         }

                                         if(build_versions_[protocol] != version)
                                         {
                                             // Sources changed while it built: the next build reloads.
                                             return;
                                         }

                                         const bool is_built = f.get();
                                         // The flag covers the libraries this system loads; others report their
                                         // own builds.
                                         if(is_scene_script_library(protocol))
                                         {
                                             has_compilation_errors_ = !is_built;
                                         }
                                         if(is_built)
                                         {
                                             reloads_pending_.insert(protocol);
                                             ev.on_script_recompile(ctx, protocol, version);
                                         }
                                     });

                compilation_jobs_[protocol] = std::move(job);
            }
        }
    }
}

auto script_system::is_waiting_for_sources(rtti::context& ctx, const std::string& protocol) -> bool
{
    const auto in_flight = count_sources_in_flight(ctx.get_cached<asset_manager>(), protocol);
    if(in_flight == 0)
    {
        source_waits_.erase(protocol);
        return false;
    }
    const auto now = std::chrono::steady_clock::now();
    const auto [wait, is_new] = source_waits_.emplace(protocol, now);
    if(is_new)
    {
        APPLOG_TRACE("The {} scripts are built once {} script file(s) still being processed have arrived.", protocol, in_flight);
    }
    if(now - wait->second < SOURCE_WAIT_LIMIT)
    {
        return true;
    }
    APPLOG_WARNING("The {} scripts are built while {} script file(s) are still being processed, after a wait of {} seconds.",
                   protocol,
                   in_flight,
                   SOURCE_WAIT_LIMIT.count());
    source_waits_.erase(wait);
    return false;
}

void script_system::wait_for_jobs_to_finish(rtti::context& ctx)
{
    APPLOG_TRACE("Waiting for script compilation...");

    // Changes that arrived during a build stay pending until it ends, so finish the running
    // builds before flushing the pending ones.
    wait_for_compilation_jobs();

    check_for_recompile(ctx, 100s, false);

    wait_for_compilation_jobs();
}

auto script_system::is_build_pending(const std::string& protocol) const -> bool
{
    {
        std::lock_guard<std::mutex> lock(container_mutex);
        if(std::find(needs_to_recompile.begin(), needs_to_recompile.end(), protocol) != needs_to_recompile.end())
        {
            return true;
        }
    }
    return is_compiling(protocol) || reloads_pending_.contains(protocol);
}

auto script_system::is_compiling(const std::string& protocol) const -> bool
{
    auto it = compilation_jobs_.find(protocol);
    return it != compilation_jobs_.end() && it->second.valid() && !it->second.is_ready();
}

void script_system::wait_for_compilation_jobs()
{
    auto jobs = std::exchange(compilation_jobs_, {});

    for(auto& [protocol, job] : jobs)
    {
        job.wait();
    }
}

auto script_system::create_compilation_job(rtti::context& ctx,
                                           const std::string& protocol,
                                           bool debug) -> tpp::job_future<bool>
{
    uint32_t flags = 0;
    if(debug)
    {
        flags |= script_library::compilation_flags::debug;
    }

    auto& thr = ctx.get_cached<threader>();
    auto& am = ctx.get_cached<asset_manager>();

    return thr.pool->schedule(
        tpp::job_desc{"Compiling " + ex::get_type<script_library>(), protocol},
        [&am, flags, protocol, debug, builder = script_library_builder]()
        {
            auto output = get_lib_temp_compiled_key(protocol);

            std::lock_guard<std::mutex> lock(library_files_mutex);
            // Taken once the build owns the files, just before it reads the sources: a change
            // queued or saved after this point leaves the library out of date. Installs of its
            // references happen under the same lock, so the build reads the ones counted here.
            const uint64_t generation = get_source_generation(protocol);
            auto reference_installs = [&]()
            {
                std::lock_guard<std::mutex> installs_lock(container_mutex);
                return get_reference_installs(protocol);
            }();
            const uint64_t sources_stamp = get_sources_stamp(am, protocol);
            if(!builder)
            {
                APPLOG_ERROR("The {} script library cannot be built: no script compiler is installed.", protocol);
            }
            const bool is_built = builder && builder(am, protocol, fs::resolve_protocol(output), flags);
            record_library_build(protocol, generation, sources_stamp, std::move(reference_installs), debug, is_built);
            return is_built;
        });
}

auto script_system::is_library_current(rtti::context& ctx, const std::string& protocol, bool debug) -> bool
{
    uint64_t sources_stamp = 0;
    {
        std::lock_guard<std::mutex> lock(container_mutex);
        const auto it = library_builds.find(protocol);
        if(it == library_builds.end() || !it->second.is_built || it->second.is_debug != debug ||
           it->second.built_generation != it->second.source_generation ||
           it->second.reference_installs != get_reference_installs(protocol))
        {
            return false;
        }
        sources_stamp = it->second.sources_stamp;
    }
    if(get_sources_stamp(ctx.get_cached<asset_manager>(), protocol) != sources_stamp)
    {
        return false;
    }
    // A build waits at its temp key until a domain load moves it to the compiled key.
    fs::error_code ec;
    return fs::exists(fs::resolve_protocol(get_lib_temp_compiled_key(protocol)), ec) ||
           fs::exists(fs::resolve_protocol(get_lib_compiled_key(protocol)), ec);
}

void script_system::set_library_builder(library_builder builder)
{
    script_library_builder = std::move(builder);
}

auto script_system::build_library_to(asset_manager& am, const std::string& protocol, const fs::path& output, bool debug)
    -> bool
{
    const uint32_t flags = debug ? uint32_t(script_library::compilation_flags::debug) : 0u;
    // Every build compiles at the same temp path, whatever its output.
    std::lock_guard<std::mutex> lock(library_files_mutex);
    return script_library_builder && script_library_builder(am, protocol, output, flags);
}

void script_system::register_library(library_desc desc)
{
    auto& registry = get_library_registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    for(auto& registered : registry.libraries)
    {
        if(registered.name == desc.name)
        {
            registered = std::move(desc);
            return;
        }
    }
    registry.libraries.emplace_back(std::move(desc));
}

auto script_system::get_library_protocol(const std::string& library) -> std::string
{
    const auto desc = find_registered_library(library);
    return desc ? desc->protocol : library;
}

auto script_system::get_library_references(const std::string& library) -> std::vector<std::string>
{
    const auto desc = find_registered_library(library);
    return desc ? desc->references : std::vector<std::string>{};
}

auto script_system::get_script_library(const std::string& key) -> std::string
{
    const auto script_key = fs::convert_to_protocol(fs::path(key));
    const auto protocol = fs::extract_protocol(script_key).generic_string();
    auto& registry = get_library_registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    for(const auto& library : registry.libraries)
    {
        if(library.folder.empty() || library.protocol != protocol)
        {
            continue;
        }
        for(const auto& folder : script_key.parent_path())
        {
            if(folder.generic_string() == library.folder)
            {
                return library.name;
            }
        }
    }
    return protocol;
}

auto script_system::get_library_scripts(asset_manager& am, const std::string& library) -> std::vector<std::string>
{
    std::vector<std::string> keys;
    for(const auto& asset : am.get_assets<script>(get_library_protocol(library)))
    {
        if(asset && get_script_library(asset.id()) == library)
        {
            keys.emplace_back(asset.id());
        }
    }
    return keys;
}

auto script_system::is_waiting_for_references(const std::string& library, const std::vector<std::string>& scheduled) const
    -> bool
{
    for(const auto& reference : get_library_references(library))
    {
        if(std::find(scheduled.begin(), scheduled.end(), reference) != scheduled.end() || is_compiling(reference) ||
           reloads_pending_.contains(reference))
        {
            return true;
        }
        std::lock_guard<std::mutex> lock(container_mutex);
        if(std::find(needs_to_recompile.begin(), needs_to_recompile.end(), reference) != needs_to_recompile.end())
        {
            return true;
        }
    }
    return false;
}

void script_system::set_needs_recompile(const std::string& protocol, bool now)
{
    if(!initted)
    {
        return;
    }
    // Queue first, then raise the flag: check_for_recompile takes the queue once it sees the flag, so a
    // flag raised first can be taken with the queue still empty, leaving the protocol queued unflagged.
    {
        std::lock_guard<std::mutex> lock(container_mutex);
        mark_sources_changed(protocol);
        if(std::find(std::begin(needs_to_recompile), std::end(needs_to_recompile), protocol) ==
           std::end(needs_to_recompile))
        {
            needs_to_recompile.emplace_back(protocol);
        }
    }
    needs_recompile = now ? recompile_command::compile_now : recompile_command::compile_at_schedule;
}

auto script_system::get_script_debug_mode() -> bool
{
    return debug_mode;
}

void script_system::set_script_debug_mode(bool debug)
{
    debug_mode = debug;
}

auto script_system::get_lib_name(const std::string& library) -> std::string
{
    return library + LIBRARY_FILE_SUFFIX;
}

auto script_system::get_lib_data_key(const std::string& library) -> std::string
{
    return get_lib_name(get_library_protocol(library) + ex::get_data_directory() + "/" + library);
}

auto script_system::get_lib_temp_compiled_key(const std::string& library) -> std::string
{
    return get_lib_name(get_library_protocol(library) + ex::get_compiled_directory() + "/temp-" + library);
}

auto script_system::get_lib_compiled_key(const std::string& library) -> std::string
{
    return get_lib_name(get_library_protocol(library) + ex::get_compiled_directory() + "/" + library);
}

void script_system::on_sensor_enter(entt::handle sensor, entt::handle other, const std::vector<manifold_point>& manifolds)
{
    if(!other || !sensor)
    {
        return;
    }
    auto comp = sensor.try_get<script_component>();
    if(!comp)
    {
        return;
    }

    try
    {
        comp->on_sensor_enter(other, manifolds);
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
}

void script_system::on_sensor_exit(entt::handle sensor,
                                   entt::handle other,
                                   const std::vector<manifold_point>& manifolds,
                                   contact_end_reason reason)
{
    // Exits synthesized at removal run in the pre-destroy phase, so both sides are
    // still valid here. This guard only catches genuinely stale pairs.
    if(!other || !sensor)
    {
        return;
    }

    auto comp = sensor.try_get<script_component>();
    if(!comp)
    {
        return;
    }

    try
    {
        comp->on_sensor_exit(other, manifolds, reason);
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
}

void script_system::on_collision_enter(entt::handle a, entt::handle b, const std::vector<manifold_point>& manifolds)
{
    if(!a || !b)
    {
        return;
    }

    try
    {
        {
            auto comp = a.try_get<script_component>();
            if(comp)
            {
                comp->on_collision_enter(b, manifolds, true);
            }
        }

        {
            auto comp = b.try_get<script_component>();
            if(comp)
            {
                comp->on_collision_enter(a, manifolds, false);
            }
        }
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
}

void script_system::on_joint_break(entt::handle joint,
                                   entt::handle body_a,
                                   entt::handle body_b,
                                   const math::vec3& force,
                                   const math::vec3& torque)
{
    const float force_magnitude = math::length(force);
    const float torque_magnitude = math::length(torque);
    std::array<entt::handle, 3> receivers{joint, body_a, body_b};
    for(size_t i = 0; i < receivers.size(); ++i)
    {
        const auto receiver = receivers[i];
        const bool is_repeat = std::find(receivers.begin(), receivers.begin() + std::ptrdiff_t(i), receiver) !=
                               receivers.begin() + std::ptrdiff_t(i);
        if(!receiver || is_repeat)
        {
            continue;
        }
        if(auto* comp = receiver.try_get<script_component>())
        {
            comp->on_joint_break(joint, body_a, body_b, force_magnitude, torque_magnitude);
        }
    }
}

void script_system::on_destructible_break(entt::handle destructible, const destructible_break& record)
{
    if(!destructible)
    {
        return;
    }
    if(auto* comp = destructible.try_get<script_component>())
    {
        comp->on_destructible_break(record);
    }
}

void script_system::on_collision_exit(entt::handle a,
                                      entt::handle b,
                                      const std::vector<manifold_point>& manifolds,
                                      contact_end_reason reason)
{
    if(!a || !b)
    {
        return;
    }

    // The reason is stated from the receiver's point of view, so the side that is
    // going away sees "self", the survivor sees "other".
    const auto reason_for_a = reason;
    const auto reason_for_b = mirror_contact_end_reason(reason);

    try
    {
        {
            auto comp = a.try_get<script_component>();
            if(comp)
            {
                comp->on_collision_exit(b, manifolds, true, reason_for_a);
            }
        }

        {
            auto comp = b.try_get<script_component>();
            if(comp)
            {
                comp->on_collision_exit(a, manifolds, false, reason_for_b);
            }
        }
    }
    catch(const dotnet::exception& e)
    {
        log_exception(e);
    }
}

auto script_system::has_compilation_errors() const -> bool
{
    return has_compilation_errors_;
}

} // namespace unravel
