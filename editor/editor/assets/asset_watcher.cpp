#include "asset_watcher.h"
#include "engine/ui/ui_tree.h"
#include "filesystem/filesystem.h"
#include "threadpp/thread.h"
#include <engine/animation/animation.h>
#include <engine/assets/asset_manager.h>
#include <asset_compiler/asset_compiler.h>
#include <asset_compiler/asset_dependencies.h>
#include <engine/assets/impl/asset_extensions.h>
#include <asset_compiler/asset_manifest.h>
#include <asset_compiler/audio_compression.h>
#include <asset_compiler/texture_target.h>
#include <engine/assets/impl/asset_reader.h>
#include <engine/assets/impl/asset_writer.h>
#include <engine/assets/asset_dependency_graph.h>
#include <engine/audio/audio_clip.h>
#include <engine/meta/video/video_clip.hpp>
#include <engine/video/video_clip.h>
#include <engine/ecs/ecs.h>
#include <engine/ecs/prefab.h>
#include <engine/events.h>
#include <engine/physics/physics_material.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/physics/destruction/destructible.h>
#include <engine/animation/animation_controller.h>
#include <engine/rendering/font.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/renderer.h>
#include <engine/rendering/tracing/traced_mesh.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/scripting/script.h>


#include <engine/meta/assets/asset_database.hpp>
#include <engine/meta/rendering/graph_material.hpp>
#include <engine/threading/threader.h>

#include <editor/editing/editing_manager.h>
#include <editor/editing/thumbnail_invalidation.h>
#include <editor/editing/thumbnail_manager.h>

#include <concurrency/parallel.h>
#include <filesystem/watcher.h>
#include <graphics/graphics.h>
#include <hpp/string_view.hpp>
#include <logging/logging.h>

#include <algorithm>
#include <set>

namespace unravel
{
namespace
{
using namespace std::literals;

// The asset pipeline's jobs are told apart from the pool's other work by these name prefixes; the
// script library build is named "Compiling" too.
constexpr hpp::string_view COMPILE_JOB_PREFIX = "Compiling ";
constexpr hpp::string_view CHECKING_DEPENDENCIES_JOB_PREFIX = "Checking dependencies of ";

auto is_asset_pipeline_job(hpp::string_view job_name) -> bool
{
    return job_name.starts_with(COMPILE_JOB_PREFIX) || job_name.starts_with(CHECKING_DEPENDENCIES_JOB_PREFIX);
}

template<typename T>
auto get_job_name() -> std::string
{
    return std::string(COMPILE_JOB_PREFIX) + ex::get_type<T>();
}

template<typename T>
auto checking_dependencies_job_name() -> std::string
{
    return std::string(CHECKING_DEPENDENCIES_JOB_PREFIX) + ex::get_type<T>();
}


template<typename T>
auto checking_for_recompilation_job_name() -> std::string
{
    return fmt::format("Checking for recompilation of {}", ex::get_type<T>());
}



auto get_absolute_source_path(const fs::path& source_file_path) -> fs::path
{
    auto absolute_source = fs::resolve_protocol(
        fs::replace(fs::convert_to_protocol(source_file_path), ex::get_meta_directory(), ex::get_data_directory()));
    if(absolute_source.extension() == ".meta")
    {
        absolute_source.replace_extension();
    }
    return absolute_source;
}

/// Check if recompilation is needed based on manifest.
/// Resolves include dependencies via asset_compiler::resolve_dependencies<T> so that
/// changes in included files are detected through the combined SHA.
template<typename T>
auto needs_recompilation(const fs::path& source_file_path, const fs::path& compiled_output_path) -> bool
{
    fs::error_code err;
    if(!fs::exists(compiled_output_path, err) || err)
    {
        APPLOG_WARNING("Compiled output does not exist for {}, recompilation needed", compiled_output_path.string());
        return true;
    }
    auto manifest_path = asset_compiler::get_manifest_path(compiled_output_path);
    if(!fs::exists(manifest_path, err) || err)
    {
        APPLOG_WARNING("Manifest does not exist for {}, recompilation needed", compiled_output_path.string());
        return true;
    }
    asset_compiler::asset_manifest manifest;
    if(!asset_compiler::load_manifest(manifest_path, manifest))
    {
        APPLOG_WARNING("Failed to load manifest for {}, recompilation needed", compiled_output_path.string());
        return true;
    }

    if(asset_compiler::is_compiled_format_changed(source_file_path, manifest))
    {
        APPLOG_WARNING("Compiled format changed for {}, recompilation needed", compiled_output_path.string());
        return true;
    }

    // A texture's parameters come from the project's defaults too, and a manifest from before they were recorded
    // names none: the defaults it was compiled with are unknown, so it compiles again.
    if constexpr(std::is_same_v<T, gfx::texture>)
    {
        if(manifest.compile_parameters != asset_compiler::get_editor_texture_compile_parameters(source_file_path))
        {
            // Every texture once after an engine update changes the parameters: no warning each.
            APPLOG_INFO("Compile parameters changed for {}, recompilation needed", compiled_output_path.string());
            return true;
        }
    }
    // A material compiles again when its shader for the editor's renderer is missing or of other code: a project last
    // opened with another renderer has none. A shader that did not compile is tried again once per start: the failure
    // may have been the compiler's (it could not run), not the code's.
    if constexpr(std::is_same_v<T, material>)
    {
        const auto& renderer = gfx::get_current_renderer_filename_extension();
        const auto shader_output = get_graph_material_shader_file(compiled_output_path.string(), renderer);
        if(asset_compiler::compiles_shaders_for_current_renderer() &&
           !asset_compiler::is_graph_material_shader_compiled(source_file_path, shader_output))
        {
            APPLOG_INFO("Shader for this renderer missing or out of date for {}, recompilation needed",
                        compiled_output_path.string());
            return true;
        }
    }
    // A clip's pictures lie in its data file: without it the clip does not play.
    if constexpr(std::is_same_v<T, video_clip>)
    {
        if(!fs::exists(get_video_data_file(compiled_output_path.string()), err))
        {
            APPLOG_WARNING("Video data file does not exist for {}, recompilation needed", compiled_output_path.string());
            return true;
        }
    }
    // A clip on Project Default compiles again when the project's default changed while the project was closed.
    if constexpr(std::is_same_v<T, audio_clip>)
    {
        if(manifest.compile_parameters != asset_compiler::get_editor_audio_compile_parameters(source_file_path))
        {
            APPLOG_INFO("Compile parameters changed for {}, recompilation needed", compiled_output_path.string());
            return true;
        }
    }

    std::vector<fs::path> deps;
    asset_compiler::resolve_dependencies<T>(get_absolute_source_path(source_file_path), deps);
    if(asset_compiler::is_source_file_changed(source_file_path, manifest, deps))
    {
        APPLOG_WARNING("Source file changed for {}, recompilation needed", compiled_output_path.string());
        return true;
    }

    return false;
}

template<typename T>
auto has_depencency(const fs::path& file, const fs::path& dep_to_check) -> bool
{
    std::vector<fs::path> dependecies;
    asset_compiler::resolve_dependencies<T>(file, dependecies);
    for(const auto& dep : dependecies)
    {
        // Filesystem IDENTITY, not lexical equality. Recorded dependencies keep the include's
        // spelling - embedded "..", mixed separators, source casing - while the watcher event
        // carries the OS-native path of the same file. A lexical find silently misses those
        // pairs, and a missed dependency is not an error, it is a STALE BINARY: touching a
        // shared header (lighting.sh, fs_pbr_lighting.sh) recompiled nothing that included it.
        fs::error_code err;
        if(fs::equivalent(dep, dep_to_check, err) && !err)
        {
            return true;
        }
        if(dep.lexically_normal() == dep_to_check.lexically_normal())
        {
            return true;
        }
    }
    return false;
}

auto remove_meta_tag(const fs::path& synced_path) -> fs::path
{
    return fs::replace(synced_path, ".meta", "");
}

auto remove_meta_tag(const std::vector<fs::path>& synced_paths) -> std::vector<fs::path>
{
    std::decay_t<decltype(synced_paths)> reduced;
    reduced.reserve(synced_paths.size());
    for(const auto& synced_path : synced_paths)
    {
        reduced.emplace_back(remove_meta_tag(synced_path));
    }
    return reduced;
}

/// The files a graph material's compile writes beside its compiled file @p synced_path: its shader for each renderer,
/// and the path tracer's shader of its graph where the editor's path tracer compiled one.
auto get_graph_material_shader_files(const fs::path& synced_path) -> std::vector<fs::path>
{
    std::vector<fs::path> files;
    const auto compiled = remove_meta_tag(synced_path).string();
    for(int type = bgfx::RendererType::Noop + 1; type < bgfx::RendererType::Count; ++type)
    {
        const auto& extension = gfx::get_renderer_filename_extension(bgfx::RendererType::Enum(type));
        if(!extension.empty())
        {
            files.emplace_back(get_graph_material_shader_file(compiled, extension));
            files.emplace_back(asset_compiler::get_graph_material_path_hit_shader_file(compiled, extension));
        }
    }
    return files;
}

/// The files a mesh keeps beside its compiled file @p synced_path: the mesh as rays meet it, and the textures its
/// compile did not find.
auto get_mesh_companion_files(const fs::path& synced_path) -> std::vector<fs::path>
{
    const auto compiled = remove_meta_tag(synced_path).string();
    return {get_traced_mesh_file(compiled), asset_compiler::get_missing_textures_file(compiled)};
}

/// The file a Video Clip's data lies in beside its compiled file @p synced_path.
auto get_video_clip_data_files(const fs::path& synced_path) -> std::vector<fs::path>
{
    return {get_video_data_file(remove_meta_tag(synced_path).string())};
}

/// The files a type's assets keep beside their compiled file, by the compiled file's path.
using files_beside_t = std::vector<fs::path> (*)(const fs::path& synced_path);

/// The files a compile of a @p T writes beside its compiled file, its manifest aside: they move and go with it.
template<typename T>
auto get_compiled_files_beside() -> files_beside_t
{
    if constexpr(std::is_same_v<T, mesh>)
    {
        return get_mesh_companion_files;
    }
    else if constexpr(std::is_same_v<T, material>)
    {
        return get_graph_material_shader_files;
    }
    else if constexpr(std::is_same_v<T, video_clip>)
    {
        return get_video_clip_data_files;
    }
    else
    {
        return nullptr;
    }
}

/// @p on_removed for a type whose assets keep @p files_beside: they go with the compiled file.
auto remove_files_beside_too(const fs::syncer::on_entry_removed_t& on_removed, files_beside_t files_beside)
    -> fs::syncer::on_entry_removed_t
{
    return [on_removed, files_beside](const std::string& ext, const fs::path& ref_path, const std::vector<fs::path>& synced_paths)
    {
        auto paths = synced_paths;
        for(const auto& synced_path : synced_paths)
        {
            const auto files = files_beside(synced_path);
            paths.insert(paths.end(), files.begin(), files.end());
        }
        on_removed(ext, ref_path, paths);
    };
}

/// @p on_renamed for a type whose assets keep @p files_beside: they move with the compiled file.
auto rename_files_beside_too(const fs::syncer::on_entry_renamed_t& on_renamed, files_beside_t files_beside)
    -> fs::syncer::on_entry_renamed_t
{
    return [on_renamed, files_beside](const std::string& ext,
                                      const fs::syncer::rename_pair_t& ref_paths,
                                      const std::vector<fs::syncer::rename_pair_t>& synced_paths)
    {
        auto paths = synced_paths;
        for(const auto& [from, to] : synced_paths)
        {
            const auto old_files = files_beside(from);
            const auto new_files = files_beside(to);
            for(size_t i = 0; i < old_files.size(); ++i)
            {
                paths.emplace_back(old_files[i], new_files[i]);
            }
        }
        on_renamed(ext, ref_paths, paths);
    };
}

void unwatch(std::vector<uint64_t>& watchers)
{
    for(const auto& id : watchers)
    {
        fs::watcher::unwatch(id);
    }
    watchers.clear();
}

auto get_asset_key(const fs::path& path) -> std::string
{
    auto p = ex::get_source_path_from_compiled(path);
    auto data_key = fs::convert_to_protocol(p);
    auto key =
        fs::replace(data_key.generic_string(), ex::get_compiled_directory(), ex::get_data_directory()).generic_string();
    return key;
}

auto get_meta_key(const fs::path& path) -> std::string
{
    auto p = ex::get_source_path_from_compiled(path);
    auto data_key = fs::convert_to_protocol(p);
    auto key =
        fs::replace(data_key.generic_string(), ex::get_compiled_directory(), ex::get_meta_directory()).generic_string();
    return key + ".meta";
}

/// The other file that already holds @p uid while it still exists: a copy of a file made together with its .meta
/// (a folder copied outside the editor) claims the id of the original. Empty when the id is free, is @p ref_path's
/// own, or names a file that is gone (a move reported as a new file).
auto find_other_holder_of_uid(const asset_manager& am, const hpp::uuid& uid, const fs::path& ref_path) -> std::string
{
    const auto holder = am.get_metadata(uid);
    if(holder.location.empty())
    {
        return {};
    }
    const auto own_key = fs::convert_to_protocol(ref_path).generic_string();
    if(fs::make_path_key(holder.location) == fs::make_path_key(own_key))
    {
        return {};
    }
    fs::error_code ec;
    if(!fs::has_known_protocol(holder.location) || !fs::exists(fs::resolve_protocol(holder.location), ec))
    {
        return {};
    }
    return holder.location;
}

/// False when @p key's source is gone: the compiled file @p entry_path left behind is removed. Its .meta is removed
/// only on @p is_initial_listing (a source deleted while the editor was closed). Live, the meta syncer owns metas,
/// and a compile that lands while its source is being moved would otherwise delete the .meta - and the asset's id -
/// before the rename carried it to the new path.
template<typename T>
auto check_files_integrity(const std::string& key, const fs::path& entry_path, bool is_initial_listing) -> bool
{
    // A key that is not a protocol path means the compiled file could not be mapped back to its source. It is
    // not known to be an orphan, so it is neither deleted nor used.
    if(!fs::has_known_protocol(key))
    {
        APPLOG_ERROR("{} does not map to a source asset (key {}). Leaving it in place.", entry_path.string(), key);
        return false;
    }
    fs::error_code ec;
    auto key_path = fs::resolve_protocol(key);

    if(!fs::exists(key_path, ec))
    {
        APPLOG_WARNING("{} does not exist. Cleaning up compiled...", key);
        fs::remove(entry_path, ec);
        fs::remove(asset_compiler::get_manifest_path(entry_path), ec);
        if(const auto files_beside = get_compiled_files_beside<T>())
        {
            for(const auto& file : files_beside(entry_path))
            {
                fs::remove(file, ec);
            }
        }

        auto meta = get_meta_key(entry_path);
        auto meta_path = fs::resolve_protocol(meta);
        if(is_initial_listing && fs::exists(meta_path, ec))
        {
            APPLOG_WARNING("{} does not exist. Cleaning up meta...", key);
            fs::remove(meta_path, ec);
        }

        return false;
    }

    return true;
}

/// Queues the builds of the script libraries that a script or a library at @p key belongs to; other assets have none.
template<typename T>
void queue_script_builds(const std::string& key)
{
    if constexpr(std::is_same_v<T, script>)
    {
        script_system::set_needs_recompile(script_system::get_script_library(key));
    }
    else if constexpr(std::is_same_v<T, plugin_library>)
    {
        const auto library = script_system::get_script_library(key);
        if(script_system::get_library_protocol(library) != "app")
        {
            return;
        }
        script_system::set_needs_recompile(library);
        // The editor scripts use the game's libraries too.
        script_system::set_needs_recompile(asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY);
    }
}

template<typename T>
auto watch_assets(rtti::context& ctx, const fs::path& dir, const fs::pattern_filter& filter, bool reload_async)
    -> uint64_t
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& ts = ctx.get_cached<threader>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();
    auto& aw = ctx.get_cached<asset_watcher>();

    fs::path watch_dir = fs::path(dir).make_preferred();
    hpp::source_location loc = hpp::source_location::current();
    auto callback = [&am, &ts, &tm, &em, &aw, loc](const auto& entries, bool is_initial_list)
    {
        std::set<hpp::uuid> changed;
        // Written by asset_watcher::compile_now, which reloaded them and re-synced what follows them: only their
        // thumbnails are left to refresh.
        std::set<hpp::uuid> loaded_by_compile_now;
        std::set<hpp::uuid> removed;
        // Dependents of every UUID in `removed`, computed *before* unload.
        // Once `am.unload_asset` runs it invalidates the shared
        // `asset_link_t`, after which other handles (e.g. a material's
        // texture slot) report nil UUIDs and dependent enumeration silently
        // misses them. Capturing here preserves the still-valid chain.
        std::set<hpp::uuid> removed_dependents;

        for(const auto& entry : entries)
        {
            auto key = get_asset_key(entry.path);

            // APPLOG_TRACE_LOC(loc.file_name(), int(loc.line()), loc.function_name(), "{}", fs::to_string(entry));

            if(entry.type == fs::file_type::regular)
            {
                if(entry.status == fs::watcher::entry_status::removed)
                {
                    auto asset = am.find_asset<T>(key);
                    if(asset)
                    {
                        const auto uid = asset.uid();
                        removed.emplace(uid);

                        const auto deps = asset_deps::find_transitive_loaded_dependents(am, uid);
                        removed_dependents.insert(deps.begin(), deps.end());

                        am.unload_asset<T>(key);
                    }
                   
                    queue_script_builds<T>(key);
                }
                else if(entry.status == fs::watcher::entry_status::renamed)
                {
                    auto old_key = get_asset_key(entry.last_path);
                    am.rename_asset<T>(old_key, key);

                    // A move into or out of a folder of editor scripts changes the library on both sides.
                    queue_script_builds<T>(old_key);
                    queue_script_builds<T>(key);
                }
                else // created or modified
                {
                    if(check_files_integrity<T>(key, entry.path, is_initial_list))
                    {
                        if(!is_initial_list && aw.take_loaded_write(entry.path))
                        {
                            if(auto asset = am.find_asset<T>(key))
                            {
                                loaded_by_compile_now.emplace(asset.uid());
                            }
                        }
                        else
                        {
                            load_flags flags = is_initial_list ? load_flags::standard : load_flags::reload;
                            auto asset = am.get_asset<T>(key, flags, load_mode::deferred);
                            if(asset)
                            {
                                changed.emplace(asset.uid());
                            }
                        }
                    }

                    queue_script_builds<T>(key);
                }
            }
        }

        // The first listing reloads nothing: it reports the files as they are on disk. No instance has a change to
        // re-sync, and no thumbnail exists yet to refresh, since closing a project clears them.
        if(is_initial_list || (changed.empty() && removed.empty() && loaded_by_compile_now.empty()))
        {
            return;
        }

        // On-process: a prefab update re-syncs its instances (destroys and recreates entities), which a wait of
        // the main thread in a render pass or a scene load would otherwise run in the middle of that work.
        tpp::invoke_on_process(tpp::main_thread::get_id(),
                    [&tm, &em, &am, changed, removed, removed_dependents, loaded_by_compile_now]()
                    {
                        // A change in any of these types can visually
                        // affect a prefab thumbnail (texture in a
                        // material, material on a mesh, mesh in a
                        // model_component, animation on a prefab).
                        // Because prefabs are stored as opaque serialized
                        // buffers we don't walk them for explicit
                        // references - instead the cascade conservatively
                        // marks every loaded prefab thumbnail dirty when
                        // one of these renderable types changes.

                        constexpr bool affects_prefabs =
                            std::is_same_v<T, gfx::texture> ||
                            std::is_same_v<T, material> ||
                            std::is_same_v<T, mesh> ||
                            std::is_same_v<T, animation_clip>;

                        // Deletions: drop the removed thumbnails, regen
                        // every (pre-captured) dependent so missing-slot
                        // visuals propagate.
                        asset_deps::cascade_thumbnail_remove(am,
                                                             tm,
                                                             removed,
                                                             removed_dependents,
                                                             affects_prefabs);

                        for(const auto& uid : changed)
                        {
                            asset_deps::cascade_thumbnail_regen(am, tm, uid, affects_prefabs);

                            if constexpr(std::is_same<T, prefab>::value)
                            {
                                auto asset = am.get_asset<T>(uid);
                                em.on_prefab_updated(asset);
                            }
                        }
                        for(const auto& uid : loaded_by_compile_now)
                        {
                            asset_deps::cascade_thumbnail_regen(am, tm, uid, affects_prefabs);
                        }
                    });
    };

    std::stringstream ss;
    for(const auto& pattern : filter.get_include_patterns())
    {
        ss << pattern.get_pattern() << " ";
    }
    return fs::watcher::watch(watch_dir, filter, true, true, 500ms, callback, "Asset Watcher " + ss.str());
}

template<typename T>
auto watch_assets_depenencies(rtti::context& ctx, const fs::path& dir, const fs::pattern_filter& filter) -> uint64_t
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& ts = ctx.get_cached<threader>();

    fs::path watch_dir = fs::path(dir).make_preferred();

    auto callback = [&am, &ts](const auto& entries, bool is_initial_list)
    {
        if(is_initial_list)
        {
            return;
        }

        for(const auto& entry : entries)
        {
            APPLOG_TRACE("[DEPWATCH] event {} type={} status={}",
                        entry.path.string(),
                        int(entry.type),
                        int(entry.status));

            if(entry.type == fs::file_type::regular)
            {
                if(entry.status == fs::watcher::entry_status::removed)
                {
                }
                else if(entry.status == fs::watcher::entry_status::renamed)
                {
                }
                else // created or modified
                {
                    auto task = ts.pool->schedule(checking_dependencies_job_name<T>(),
                                                  [&am, entry]()
                                                  {
                                                      auto assets = am.get_assets<T>();
                                                      APPLOG_TRACE("[DEPWATCH] job for {}: {} assets", entry.path.string(), assets.size());
                                                      size_t touched = 0;
                                                      for(const auto& asset : assets)
                                                      {
                                                          auto meta = am.get_metadata(asset.uid());
                                                          auto absolute_path = fs::resolve_protocol(meta.location);
                                                          if(meta.location.empty())
                                                          {
                                                              APPLOG_TRACE("[DEPWATCH] asset {} has empty location", asset.id());
                                                              continue;
                                                          }
                                                          if(has_depencency<T>(absolute_path, entry.path))
                                                          {
                                                              APPLOG_TRACE("[DEPWATCH] touch {}", absolute_path.string());
                                                              fs::watcher::touch(absolute_path, false);
                                                              ++touched;
                                                          }
                                                      }
                                                      APPLOG_INFO("[DEPWATCH] {} changed: touched {} dependent {} source(s)",
                                                                  entry.path.filename().string(),
                                                                  touched,
                                                                  ex::get_type<T>());
                                                  });
                }
            }
        }
    };

    std::stringstream ss;
    for(const auto& pattern : filter.get_include_patterns())
    {
        ss << pattern.get_pattern() << " ";
    }
    return fs::watcher::watch(watch_dir, filter, true, true, 500ms, callback, "Asset Dependencies Watcher " + ss.str());
}

/// Compiles @p output from @p ref_path. A reader that throws on a malformed source, such as a material file that is
/// not JSON, fails the compile with the exception's message logged.
template<typename T>
auto compile_catching_exceptions(asset_manager& am, const fs::path& ref_path, const fs::path& output) -> bool
{
    try
    {
        return asset_compiler::compile<T>(am, ref_path, output);
    }
    catch(const std::exception& e)
    {
        APPLOG_ERROR("Failed compilation of {0} with error: {1}", remove_meta_tag(ref_path).string(), e.what());
        return false;
    }
}

/// Compiles @p output from @p ref_path and records the result with @p failures under the source @p key: a failure
/// with the errors the compile logged, a success that forgets an earlier failure.
/// @return Whether the compile succeeded.
template<typename T>
auto compile_recording_failure(asset_manager& am,
                               asset_compiler::compile_failures& failures,
                               const fs::path& ref_path,
                               const std::string& key,
                               const fs::path& output) -> bool
{
    asset_compiler::compile_error_recorder recorder;
    const auto compile = failures.begin_compile();
    if(compile_catching_exceptions<T>(am, ref_path, output))
    {
        failures.record_success(key, output.string(), compile);
        return true;
    }
    failures.record_failure(key, output.string(), compile, recorder.take_errors());
    return false;
}

template<typename T>
static void add_to_syncer(rtti::context& ctx,
                          fs::syncer& syncer,
                          asset_compiler::compile_gate& gate,
                          asset_compiler::compile_failures& failures,
                          const fs::syncer::on_entry_removed_t& on_removed,
                          const fs::syncer::on_entry_renamed_t& on_renamed)
{
    auto& ts = ctx.get_cached<threader>();
    auto& am = ctx.get_cached<asset_manager>();

    auto on_modified = [&ts, &am, &gate, &failures](const std::string& ext,
                                  const auto& ref_path,
                                  const auto& synced_paths,
                                  bool is_initial_listing,
                                  const std::vector<fs::path>& /*changed_synced_paths*/)
    {
        auto paths = remove_meta_tag(synced_paths);

        for(const auto& output : paths)
        {
            if(is_initial_listing && !needs_recompilation<T>(ref_path, output))
            {
                continue;
            }

            auto key = get_asset_key(output);
            if(check_files_integrity<T>(key, output, is_initial_listing))
            {
                // The file shows as compiling again until the compile asked for here ends.
                failures.request(key, output.string());
                auto job_name = get_job_name<T>();
                auto task = ts.pool->schedule(tpp::job_desc{job_name, key},
                                              [&am, &gate, &failures, ref_path, key, output, job_name]()
                                              {
                                                  // A compile can hold every thread it parallelises over for minutes
                                                  // (a mesh's distance-field bake), so it runs its loops on the
                                                  // background pool, never on the one the frame's loops wait for.
                                                  const poolstl::background_scope background;
                                                  // While the file compiles, this request only makes that compile
                                                  // run again when it is done (asset_compiler::compile_gate).
                                                  gate.run(output.string(),
                                                           [&]
                                                           {
                                                               APPLOG_TRACE_PERF_NAMED_ALLOC(std::chrono::milliseconds, fmt::format("{} - {}", job_name, output.string()));
                                                               compile_recording_failure<T>(am, failures, ref_path, key, output);
                                                           });
                                              });
            }
        }
    };

    // The files a compile wrote beside the compiled asset go and move with it.
    const auto files_beside = get_compiled_files_beside<T>();
    const auto on_removed_too = files_beside ? remove_files_beside_too(on_removed, files_beside) : on_removed;
    const auto on_renamed_too = files_beside ? rename_files_beside_too(on_renamed, files_beside) : on_renamed;

    // The rename moves the compiled asset and its manifest along with the meta. A compile still writing the old
    // path when the source moved finishes there and is discarded (its source is gone), which leaves the new path
    // without a compiled asset or with one older than its source: that one is compiled again, as an edit would be.
    auto on_renamed_and_current = [on_renamed_too, on_modified](const std::string& ext,
                                                                const fs::syncer::rename_pair_t& ref_paths,
                                                                const std::vector<fs::syncer::rename_pair_t>& synced_paths)
    {
        on_renamed_too(ext, ref_paths, synced_paths);
        std::vector<fs::path> stale;
        for(const auto& synced_path : synced_paths)
        {
            if(needs_recompilation<T>(ref_paths.second, remove_meta_tag(synced_path.second)))
            {
                stale.push_back(synced_path.second);
            }
        }
        if(!stale.empty())
        {
            on_modified(ext, ref_paths.second, stale, false, {});
        }
    };

    for(const auto& type : ex::get_suported_formats<T>())
    {
        syncer.set_mapping(type + ".meta",
                           {".asset"},
                           on_modified,
                           on_modified,
                           on_removed_too,
                           on_renamed_and_current);
    }
}

template<typename T>
static void watch_synced(rtti::context& ctx, std::vector<uint64_t>& watchers, const fs::path& dir)
{
    // One watch for all of the type's formats: each watch lists the whole folder when it starts.
    std::vector<std::string> patterns;
    for(const auto& type : ex::get_suported_formats<T>())
    {
        patterns.push_back("*" + type + ".asset");
    }
    watchers.push_back(watch_assets<T>(ctx, dir, fs::pattern_filter(patterns), true));
}

template<>
void add_to_syncer<gfx::shader>(rtti::context& ctx,
                                fs::syncer& syncer,
                                asset_compiler::compile_gate& gate,
                                asset_compiler::compile_failures& failures,
                                const fs::syncer::on_entry_removed_t& on_removed,
                                const fs::syncer::on_entry_renamed_t& on_renamed)
{
    auto& ts = ctx.get_cached<threader>();
    auto& am = ctx.get_cached<asset_manager>();

    auto on_modified = [&ts, &am, &gate, &failures](const std::string& ext,
                                  const auto& ref_path,
                                  const auto& synced_paths,
                                  bool is_initial_listing,
                                  const std::vector<fs::path>& /*changed_synced_paths*/)
    {
        auto paths = remove_meta_tag(synced_paths);
        if(paths.empty())
        {
            return;
        }
        const auto& platform_supported = gfx::get_renderer_platform_supported_filename_extensions();

        for(const auto& output : paths)
        {
            auto extension = output.extension().string();
            auto it =
                std::find(std::begin(platform_supported), std::end(platform_supported), extension);

            if(it == std::end(platform_supported))
            {
                continue;
            }

            if(is_initial_listing && !needs_recompilation<gfx::shader>(ref_path, output))
            {
                continue;
            }

            auto key = get_asset_key(output);
            if(check_files_integrity<gfx::shader>(key, output, is_initial_listing))
            {
                bool high_priority = gfx::get_current_renderer_filename_extension() == extension;
                tpp::priority::group priority = high_priority ? tpp::priority::normal() : tpp::priority::low();

                failures.request(key, output.string());
                auto job_name = fmt::format("{} ({})", get_job_name<gfx::shader>(), extension);
                auto task = ts.pool->schedule(tpp::job_desc{job_name, key},
                                              priority,
                                              [&am, &gate, &failures, ref_path, key, output, job_name]()
                                              {
                                                  const poolstl::background_scope background;
                                                  gate.run(output.string(),
                                                           [&]
                                                           {
                                                               compile_recording_failure<gfx::shader>(am, failures, ref_path, key, output);
                                                           });
                                              });
            }
        }
    };

    const auto& platform_supported = gfx::get_renderer_platform_supported_filename_extensions();
    std::vector<std::string> supported_extensions;
    supported_extensions.reserve(platform_supported.size());
    for(const auto& extension : platform_supported)
    {
        supported_extensions.push_back(".asset" + extension);
    }
    for(const auto& type : ex::get_suported_formats<gfx::shader>())
    {
        syncer.set_mapping(type + ".meta",
                           supported_extensions,
                           on_modified,
                           on_modified,
                           on_removed,
                           on_renamed);
    }
}

template<>
void watch_synced<gfx::shader>(rtti::context& ctx, std::vector<uint64_t>& watchers, const fs::path& dir)
{
    const auto& renderer_extension = gfx::get_current_renderer_filename_extension();
    for(const auto& type : ex::get_suported_formats<gfx::shader>())
    {
        const auto watch_id =
            watch_assets<gfx::shader>(ctx, dir, fs::pattern_filter("*" + type + ".asset" + renderer_extension), true);
        watchers.push_back(watch_id);
    }
}

} // namespace

void asset_watcher::setup_directory(rtti::context& ctx, fs::syncer& syncer)
{
    const auto on_dir_modified = [](const std::string& ext,
                                    const auto& /*ref_path*/,
                                    const auto& /*synced_paths*/,
                                    bool /*is_initial_listing*/,
                                    const std::vector<fs::path>& /*changed_synced_paths*/)
    {

    };
    const auto on_dir_removed = [](const std::string& ext, const auto& /*ref_path*/, const auto& synced_paths)
    {
        for(const auto& synced_path : synced_paths)
        {
            fs::error_code err;
            fs::remove_all(synced_path, err);
        }
    };

    const auto on_dir_renamed = [](const std::string& ext, const auto& /*ref_path*/, const auto& synced_paths)
    {
        for(const auto& synced_path : synced_paths)
        {
            fs::error_code err;
            fs::rename(synced_path.first, synced_path.second, err);
        }
    };
    syncer.set_directory_mapping(on_dir_modified, on_dir_modified, on_dir_removed, on_dir_renamed);
}

void asset_watcher::setup_meta_syncer(rtti::context& ctx,
                                      std::vector<uint64_t>& watchers,
                                      fs::syncer& syncer,
                                      const fs::path& data_dir,
                                      const fs::path& meta_dir,
                                      bool wait,
                                      const on_wait_progress_t& on_progress)
{
    setup_directory(ctx, syncer);
    auto& am = ctx.get_cached<asset_manager>();

    const auto on_file_removed = [&am](const std::string& ext, const auto& ref_path, const auto& synced_paths)
    {
        for(const auto& synced_path : synced_paths)
        {
            fs::error_code err;
            fs::remove_all(synced_path, err);

            am.remove_asset_info_for_path(ref_path);
        }
    };

    const auto on_file_renamed = [&am](const std::string& ext, const auto& ref_paths, const auto& synced_paths)
    {
        for(const auto& synced_path : synced_paths)
        {
            fs::error_code err;
            fs::rename(synced_path.first, synced_path.second, err);
        }
        // The .meta carries the id, so the entry moves with it - also when no compiled asset was there to move
        // (a compile still writing the old path), which is the compiled-asset watcher's only rename signal.
        am.rename_asset_info_for_path(ref_paths.first, ref_paths.second);
    };

    const auto on_file_modified = [&am, this](const std::string& ext,
                                              const auto& ref_path,
                                              const auto& synced_paths,
                                              bool is_initial_listing,
                                              const std::vector<fs::path>& changed_synced_paths)
    {
        for(const auto& synced_path : synced_paths)
        {
            asset_meta meta;
            fs::error_code err;
            const bool has_meta_file = fs::exists(synced_path, err);
            if(has_meta_file)
            {
                load_from_file(synced_path.string(), meta);
            }
            const auto loaded_uid = meta.uid;

            bool recreate_meta_file = false;
            {
                std::lock_guard<std::mutex> lock(recreate_meta_files_queue_mutex_);
                if(!recreate_meta_files_queue_.empty())
                {
                    auto it = recreate_meta_files_queue_.find(ref_path.string());
                    if(it != recreate_meta_files_queue_.end())
                    {
                        recreate_meta_files_queue_.erase(it);
                        
                        recreate_meta_file = true;
                    }
                }
            }
            

            if(!meta.uid.is_nil())
            {
                // Two files with one id would make every reference to the first one load the second.
                const auto holder = find_other_holder_of_uid(am, meta.uid, ref_path);
                if(!holder.empty())
                {
                    const auto protocol_path = fs::convert_to_protocol(ref_path);
                    meta.uid = am.generate_metadata(protocol_path).uid;
                    APPLOG_WARNING("{} had the id of {} (a copy made together with its .meta). It gets an id of its own, "
                                   "and references keep pointing at {}.",
                                   protocol_path.generic_string(),
                                   holder,
                                   holder);
                }
            }
            if(meta.uid.is_nil() || recreate_meta_file)
            {
                auto new_meta = am.get_metadata_for_path(ref_path).meta;

                if(new_meta.uid.is_nil())
                {
                    const auto protocol_path = fs::convert_to_protocol(ref_path);
                    new_meta = am.generate_metadata(protocol_path);
                    // The first compile reads the import settings from this .meta.
                    new_meta.importer = asset_compiler::create_default_importer(ref_path);
                    am.remove_asset_info_for_path(ref_path);
                }
                
                if(new_meta.uid != meta.uid)
                {
                    meta = new_meta;
                }
            }
            meta.uid = am.add_asset_info_for_path(ref_path, meta, true);

            // Writing the .meta is what recompiles the asset (the compiled-asset syncer watches it), so
            // a changed source rewrites it. A .meta that changed in the same batch as its source (it
            // came with it: an import, a package, a pull) is compiled by that syncer already, and a
            // second write would compile the asset twice. The first listing writes only what is
            // missing or changed: rewriting every unchanged .meta would recompile the whole project.
            const bool is_meta_changed = !has_meta_file || recreate_meta_file || meta.uid != loaded_uid;
            const bool is_meta_in_batch = std::find(changed_synced_paths.begin(), changed_synced_paths.end(), synced_path) !=
                                          changed_synced_paths.end();
            const bool needs_compile_trigger = !is_initial_listing && !is_meta_in_batch;
            if(is_meta_changed || needs_compile_trigger)
            {
                save_to_file(synced_path.string(), meta);
            }
        }
    };

    for(const auto& asset_set : ex::get_all_formats())
    {
        for(const auto& type : asset_set)
        {
            syncer.set_mapping(type, {".meta"}, on_file_modified, on_file_modified, on_file_removed, on_file_renamed);
        }
    }

    for(const auto& dep_ex : ex::get_suported_dependencies_formats<gfx::shader>())
    {
        auto id = watch_assets_depenencies<gfx::shader>(ctx, data_dir, fs::pattern_filter("*" + dep_ex));
        watchers.emplace_back(id);
    }

    for(const auto& dep_ex : ex::get_suported_dependencies_formats<ui_tree>())
    {
        auto id = watch_assets_depenencies<ui_tree>(ctx, data_dir, fs::pattern_filter("*" + dep_ex));
        watchers.emplace_back(id);
    }

    for(const auto& dep_ex : ex::get_suported_dependencies_formats<material>())
    {
        auto id = watch_assets_depenencies<material>(ctx, data_dir, fs::pattern_filter("*" + dep_ex));
        watchers.emplace_back(id);
    }

    auto on_sync_progress = [on_progress](size_t completed, size_t total, const std::string& current_entry)
    {
        if(on_progress)
        {
            on_progress(completed, total, "Indexing asset metadata", current_entry);
        }
    };

    syncer.sync(data_dir, meta_dir, on_sync_progress);

    if(wait)
    {
        auto& ts = ctx.get_cached<threader>();
        APPLOG_TRACE("Waiting for jobs to complete... (this may take a while)");

        
        ts.pool->wait_all_polling(tpp::priority::category::normal,
                          [&on_progress](const tpp::thread_pool::progress_info& info)
                          {
                              if(on_progress)
                              {
                                  on_progress(info.current_job, info.total_jobs, info.name, info.detail);
                              }
                          });
    }
}

void asset_watcher::setup_cache_syncer(rtti::context& ctx,
                                       std::vector<uint64_t>& watchers,
                                       fs::syncer& syncer,
                                       const fs::path& meta_dir,
                                       const fs::path& cache_dir,
                                       bool wait,
                                       const on_wait_progress_t& on_progress)
{
    setup_directory(ctx, syncer);

    auto on_removed = [this](const std::string& ext, const auto& /*ref_path*/, const auto& synced_paths)
    {
        for(const auto& synced_path : synced_paths)
        {
            auto synced_asset = remove_meta_tag(synced_path);
            compile_failures_.forget(get_asset_key(synced_asset), synced_asset.string());

            auto manifest_path = asset_compiler::get_manifest_path(synced_asset);
            fs::error_code err;
            fs::remove_all(manifest_path, err);
            fs::remove_all(synced_asset, err);
        }
    };

    // A renamed source compiles again under its new name when its compiled file is missing or stale, which records
    // its failure anew.
    auto on_renamed = [this](const std::string& ext, const auto& /*ref_path*/, const auto& synced_paths)
    {
        for(const auto& synced_path : synced_paths)
        {
            auto synced_old_asset = remove_meta_tag(synced_path.first);
            auto synced_new_asset = remove_meta_tag(synced_path.second);
            compile_failures_.forget(get_asset_key(synced_old_asset), synced_old_asset.string());
            auto manifest_old_path = asset_compiler::get_manifest_path(synced_old_asset);
            auto manifest_new_path = asset_compiler::get_manifest_path(synced_new_asset);
            fs::error_code err;
            fs::rename(manifest_old_path, manifest_new_path, err);
            fs::rename(synced_old_asset, synced_new_asset, err);
        }
    };

    add_to_syncer<gfx::texture>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<gfx::shader>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<mesh>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<material>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<animation_clip>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<prefab>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<scene_prefab>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<physics_material>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<foliage_type>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<destructible>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<foliage_store>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<animation_controller>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<audio_clip>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<video_clip>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<font>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<script>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<plugin_library>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<ui_tree>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);
    add_to_syncer<style_sheet>(ctx, syncer, compile_gate_, compile_failures_, on_removed, on_renamed);

    auto on_sync_progress = [on_progress](size_t completed, size_t total, const std::string& current_entry)
    {
        if(on_progress)
        {
            on_progress(completed, total, "Indexing compiled assets", remove_meta_tag(fs::path(current_entry)).generic_string());
        }
    };
    syncer.sync(meta_dir, cache_dir, on_sync_progress);

    if(wait)
    {
        auto& ts = ctx.get_cached<threader>();
        APPLOG_TRACE("Waiting for jobs to complete... (this may take a while)");
        hpp::source_location loc = hpp::source_location::current();
        ts.pool->wait_all_polling(tpp::priority::category::normal,
                          [&on_progress](const tpp::thread_pool::progress_info& info)
                          {
                              if(on_progress)
                              {
                                  on_progress(info.current_job, info.total_jobs, info.name, info.detail);
                              }
                          });
    }

    watch_synced<gfx::texture>(ctx, watchers, cache_dir);
    watch_synced<gfx::shader>(ctx, watchers, cache_dir);
    watch_synced<mesh>(ctx, watchers, cache_dir);
    watch_synced<material>(ctx, watchers, cache_dir);
    watch_synced<animation_clip>(ctx, watchers, cache_dir);
    watch_synced<prefab>(ctx, watchers, cache_dir);
    watch_synced<scene_prefab>(ctx, watchers, cache_dir);
    watch_synced<physics_material>(ctx, watchers, cache_dir);
    watch_synced<foliage_type>(ctx, watchers, cache_dir);
    watch_synced<destructible>(ctx, watchers, cache_dir);
    watch_synced<foliage_store>(ctx, watchers, cache_dir);
    watch_synced<animation_controller>(ctx, watchers, cache_dir);
    watch_synced<audio_clip>(ctx, watchers, cache_dir);
    watch_synced<video_clip>(ctx, watchers, cache_dir);
    watch_synced<font>(ctx, watchers, cache_dir);
    watch_synced<script>(ctx, watchers, cache_dir);
    watch_synced<plugin_library>(ctx, watchers, cache_dir);
    watch_synced<ui_tree>(ctx, watchers, cache_dir);
    watch_synced<style_sheet>(ctx, watchers, cache_dir);

    // A destructible cuts its model's compiled file: a new one compiles the destructible again.
    for(const auto& dep_ex : ex::get_suported_dependencies_formats<destructible>())
    {
        const auto id =
            watch_assets_depenencies<destructible>(ctx, cache_dir, fs::pattern_filter("*" + dep_ex + ".asset"));
        watchers.emplace_back(id);
    }
}

asset_watcher::asset_watcher()
{
}

asset_watcher::~asset_watcher()
{
}

void asset_watcher::on_os_event(rtti::context& ctx, os::event& e)
{
    if(e.type == os::events::window)
    {
        if(e.window.type == os::window_event_id::focus_lost)
        {
            if(!os::window::is_any_focused())
            {
                // APPLOG_TRACE("Application lost focus");
                // fs::watcher::pause();
            }
        }
        if(e.window.type == os::window_event_id::focus_gained)
        {
            if(os::window::is_any_focused())
            {
                // APPLOG_TRACE("Application gained focus");
                // fs::watcher::resume();
            }
        }
    }
}

auto asset_watcher::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    auto& ev = ctx.get_cached<events>();
    ev.on_os_event.connect(sentinel_, 1000, this, &asset_watcher::on_os_event);

    return true;
}

auto asset_watcher::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    return true;
}

void asset_watcher::watch_assets(rtti::context& ctx,
                                 const std::string& protocol,
                                 bool wait,
                                 const on_wait_progress_t& on_progress)
{
    auto start_time = std::chrono::steady_clock::now();
    // A write that never reached its rename (editor killed or crashed, or a
    // compiler process outliving it) leaves its temp file behind; clear those
    // before this root is scanned and recompiled.
    asset_writer::cleanup_stale_temp_files(fs::resolve_protocol(protocol), true);
    auto& w = watched_protocols_[protocol];

    auto data_protocol = ex::get_data_directory_no_slash(protocol);
    auto meta_protocol = ex::get_meta_directory_no_slash(protocol);
    auto cache_protocol = ex::get_compiled_directory_no_slash(protocol);

    setup_meta_syncer(ctx,
                      w.watchers,
                      w.meta_syncer,
                      fs::resolve_protocol(data_protocol),
                      fs::resolve_protocol(meta_protocol),
                      wait,
                      on_progress);

    setup_cache_syncer(ctx,
                       w.watchers,
                       w.cache_syncer,
                       fs::resolve_protocol(meta_protocol),
                       fs::resolve_protocol(cache_protocol),
                       wait,
                       on_progress);

    auto end_time = std::chrono::steady_clock::now();
    auto elapsed_time = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time);
    APPLOG_TRACE("Asset watcher {} took {}ms to watch assets", protocol, elapsed_time.count());
}

void asset_watcher::unwatch_assets(rtti::context& ctx, const std::string& protocol)
{
    auto it = watched_protocols_.find(protocol);
    if(it == watched_protocols_.end())
    {
        return;
    }

    auto& w = it->second;

    unwatch(w.watchers);
    w.meta_syncer.unsync();
    w.cache_syncer.unsync();

    watched_protocols_.erase(it);
    compile_failures_.forget_protocol(protocol);

    auto& am = ctx.get_cached<asset_manager>();
    am.unload_group(protocol);
}

auto asset_watcher::get_pending_compile_jobs_count(rtti::context& ctx) const -> size_t
{
    auto& ts = ctx.get_cached<threader>();
    size_t count = 0;
    for(const auto& [name, jobs] : ts.pool->get_jobs_count_detailed())
    {
        if(is_asset_pipeline_job(name))
        {
            count += jobs;
        }
    }
    return count;
}

auto asset_watcher::get_compile_failure(const std::string& key, std::uint64_t after) const
    -> hpp::optional<std::vector<std::string>>
{
    return compile_failures_.get(key, after);
}

auto asset_watcher::get_compile_sequence() const -> std::uint64_t
{
    return compile_failures_.get_sequence();
}

auto asset_watcher::is_watched_source(const std::string& key) const -> bool
{
    const hpp::string_view source(key);
    return std::any_of(watched_protocols_.begin(),
                       watched_protocols_.end(),
                       [&](const auto& watched)
                       {
                           const auto data_folder = ex::get_data_directory_no_slash(watched.first) + "/";
                           return source.starts_with(hpp::string_view(data_folder));
                       });
}

template<typename T>
void asset_watcher::compile_now(rtti::context& ctx, const std::string& key)
{
    if(!is_watched_source(key))
    {
        return;
    }
    auto& am = ctx.get_cached<asset_manager>();
    // The files the cache syncer compiles a source's .meta to, so this compile and the watcher's share the gate
    // and the failure record.
    const auto meta_path = asset_writer::resolve_meta_file_for_key(key);
    const auto output = asset_reader::resolve_compiled_path(key);

    // A request of the watcher that comes while this compiles is served by this call's next round, so each round
    // records its result as the watcher's own compile does.
    bool compiled = false;
    compile_gate_.run_waiting(output.string(),
                              [&]
                              {
                                  compiled = compile_recording_failure<T>(am, compile_failures_, meta_path, key, output);
                              });
    if(compiled)
    {
        remember_loaded_write(output);
        auto asset = am.get_asset<T>(key, load_flags::reload, load_mode::deferred);
        if constexpr(std::is_same_v<T, prefab>)
        {
            ctx.get_cached<editing_manager>().on_prefab_updated(asset);
        }
    }
}

void asset_watcher::remember_loaded_write(const fs::path& path)
{
    fs::error_code err;
    const auto written = fs::last_write_time(path, err);
    const std::lock_guard<std::mutex> lock(loaded_writes_mutex_);
    if(err)
    {
        loaded_writes_.erase(fs::make_path_key(path.string()));
        return;
    }
    loaded_writes_[fs::make_path_key(path.string())] = written;
}

auto asset_watcher::take_loaded_write(const fs::path& path) -> bool
{
    hpp::optional<fs::file_time_type> loaded;
    {
        const std::lock_guard<std::mutex> lock(loaded_writes_mutex_);
        const auto entry = loaded_writes_.find(fs::make_path_key(path.string()));
        if(entry == loaded_writes_.end())
        {
            return false;
        }
        loaded = entry->second;
        loaded_writes_.erase(entry);
    }
    fs::error_code err;
    const auto written = fs::last_write_time(path, err);
    return !err && written == *loaded;
}

template void asset_watcher::compile_now<scene_prefab>(rtti::context& ctx, const std::string& key);
template void asset_watcher::compile_now<prefab>(rtti::context& ctx, const std::string& key);

void asset_watcher::recreate_meta_files(rtti::context& ctx, const std::string& protocol)
{
    auto& am = ctx.get_cached<asset_manager>();
    auto assets = am.get_all_assets(protocol);

    std::lock_guard<std::mutex> lock(recreate_meta_files_queue_mutex_);
    for(auto& asset : assets)
    {

        auto path = fs::resolve_protocol(asset);
        recreate_meta_files_queue_[path.string()] = true;
    }

    for(auto& kvp : recreate_meta_files_queue_)
    {
        fs::watcher::touch(fs::resolve_protocol(kvp.first), false);
    }
}

} // namespace unravel
