#include "script_library_build.h"
#include "asset_dependencies.h"
#include "script_missing_names.h"
#include "script_source_types.h"

#include <engine/assets/asset_manager.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/scripting/script.h>
#include <filesystem/filesystem.h>
#include <logging/logging.h>
#include <uuid/generate_uuid.h>

#include <dotnetpp/dotnetpp.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <mutex>
#include <set>

namespace unravel::asset_compiler
{
namespace
{
/// The name a script of the library @p library declares that the build missed, as the build's scripts write it; empty
/// when it declares none.
auto find_missing_name_in(asset_manager& am, const std::string& library, const missing_script_names& missing) -> std::string
{
    for(const auto& key : script_system::get_library_scripts(am, library))
    {
        std::ifstream file(fs::resolve_protocol(key), std::ios::binary);
        for(const auto& type : get_declared_script_types(fs::read_stream_str(file)))
        {
            if(auto name = missing.find_name_of(type); !name.empty())
            {
                return name;
            }
        }
    }
    return {};
}

/// The line a failed build of the project's own library adds when the compiler missed a name that an editor script or
/// the editor's API declares: the game's scripts cannot use them.
auto make_editor_scripts_hint(asset_manager& am,
                              const std::string& library,
                              const std::vector<script_compilation_entry>& errors) -> std::string
{
    if(library != "app")
    {
        return {};
    }
    const missing_script_names missing(errors);
    for(const char* editor_library : {PROJECT_EDITOR_SCRIPT_LIBRARY, EDITOR_SCRIPT_LIBRARY})
    {
        const auto name = find_missing_name_in(am, editor_library, missing);
        if(!name.empty())
        {
            return fmt::format("The game's scripts cannot use {0}: it belongs to the editor scripts (the scripts in a "
                               "folder named {1}) or to the editor's API. Move a type the game needs out of the {1} "
                               "folder, or the code that uses it into one.",
                               name,
                               EDITOR_SCRIPT_FOLDER);
        }
    }
    return {};
}

/**
 * @brief The parts of script libraries as they were last built, in a folder that goes with the program: a build copies a
 *        part from here while nothing it is built from changed. Builds run on worker threads.
 */
class script_part_cache
{
public:
    static auto get() -> script_part_cache&
    {
        static script_part_cache cache;
        return cache;
    }

    /// Copies the part @p name to @p file when its last build was from the same files (@p inputs), with the warnings of it.
    auto load(const std::string& name,
              const std::vector<file_stamp>& inputs,
              const fs::path& file,
              std::vector<script_compilation_entry>& warnings) const -> bool
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = parts_.find(name);
        if(found == parts_.end() || found->second.inputs != inputs || !script_system::copy_library_file(get_file(name), file))
        {
            return false;
        }
        warnings.insert(warnings.end(), found->second.warnings.begin(), found->second.warnings.end());
        return true;
    }

    /// Keeps the part @p name built into @p file.
    void store(const std::string& name,
               std::vector<file_stamp> inputs,
               const fs::path& file,
               std::vector<script_compilation_entry> warnings)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        parts_.erase(name);
        if(script_system::copy_library_file(file, get_file(name)))
        {
            parts_[name] = {std::move(inputs), std::move(warnings)};
        }
    }

private:
    struct part
    {
        std::vector<file_stamp> inputs;
        std::vector<script_compilation_entry> warnings;
    };

    script_part_cache() = default;

    auto get_file(const std::string& name) const -> fs::path
    {
        return folder_.get_path() / (name + ".dll");
    }

    mutable std::mutex mutex_;
    script_temp_folder folder_{"unravel-script-parts-"};
    std::map<std::string, part> parts_;
};

/**
 * @brief One build of a script library: its parts, then its own scripts against them, into a folder of its own, from
 *        where the whole moves to its place.
 */
class script_library_build
{
public:
    script_library_build(asset_manager& am,
                         const std::string& library,
                         const std::vector<script_set>& own_sets,
                         const fs::path& output,
                         uint32_t flags,
                         const fs::path& folder)
        : am_(am),
          library_(library),
          own_sets_(own_sets),
          output_(output),
          flags_(flags),
          file_(folder / script_system::get_lib_name(library))
    {
        for(const auto& key : script_system::get_library_scripts(am, library))
        {
            result_.files.push_back(fs::resolve_protocol(key).string());
        }
        result_.has_run = true;
        if(is_project_library())
        {
            const auto project_root = fs::resolve_protocol("app:/");
            libraries_ = list_project_libraries(project_root, am.get_database_snapshot("app:/", &is_library_key));
        }
    }

    auto run() -> bool
    {
        const bool is_engine = library_ == "engine";
        if(result_.files.empty())
        {
            script_system::remove_compiled_lib(output_);
            if(is_engine)
            {
                APPLOG_ERROR("No scripts to compile for engine");
            }
            const bool is_done = !is_engine && install_project_libraries();
            record_script_compilation(library_, {.has_run = true, .succeeded = is_done});
            return is_done;
        }
        const bool is_built = build_parts() && build_own_scripts() && install();
        log_messages();
        record_script_compilation(library_, std::move(result_));
        return is_built;
    }

private:
    auto is_editor_library() const -> bool
    {
        return library_ == PROJECT_EDITOR_SCRIPT_LIBRARY;
    }

    auto is_project_library() const -> bool
    {
        return script_system::get_library_protocol(library_) == "app";
    }

    /// Puts the project's libraries that the library's scripts can use on this computer beside the build. False when one
    /// could not be written (logged).
    auto install_project_libraries() const -> bool
    {
        if(!is_project_library())
        {
            return true;
        }
        if(!is_editor_library())
        {
            warn_about_unusable_libraries(libraries_);
        }
        // The folder is there without a library too: the load that takes it then removes those of the last build.
        fs::error_code ec;
        fs::create_directories(script_system::get_plugin_folder(output_), ec);
        return install_libraries(pick_libraries(libraries_, library_kind::dotnet, is_editor_library()),
                                 pick_libraries(libraries_, get_host_library_kind(), is_editor_library()),
                                 output_);
    }

    /// Lets a build of the project's scripts use its .NET libraries.
    void add_project_libraries(script_build& build) const
    {
        const auto files = get_library_references(libraries_, is_editor_library());
        build.references.insert(build.references.end(), files.begin(), files.end());
    }

    auto make_build(const fs::path& file) const -> script_build
    {
        script_build build;
        build.output = file;
        // The symbols name each script type's source file for the editor, in release builds too; a deploy leaves them
        // out unless its settings ask for them.
        build.has_companion_files = true;
        build.is_debug = (flags_ & script_library::compilation_flags::debug) != 0;
        // A project's scripts have fields the inspector fills, and need no documentation.
        build.reports_all_warnings = library_ == "engine";
        return build;
    }

    /// Where a set's library is: the editor's scripts use the installed parts of the game's library.
    auto get_part_file(const std::string& name, bool is_editor) const -> fs::path
    {
        const bool is_of_this_build = is_editor == is_editor_library();
        return script_system::get_library_part_file(
            is_of_this_build ? file_ : fs::resolve_protocol(script_system::get_lib_compiled_key("app")),
            name);
    }

    auto build_parts() -> bool
    {
        for(const auto& set : own_sets_)
        {
            if(!set.get_scripts(is_editor_library()).empty() && !build_part(set))
            {
                return false;
            }
        }
        return true;
    }

    auto build_part(const script_set& set) -> bool
    {
        auto build = make_build(script_system::get_library_part_file(file_, set.name));
        build.files = set.get_scripts(is_editor_library());
        build.references = get_set_references(set,
                                              is_editor_library(),
                                              [this](const std::string& name, bool is_editor)
                                              {
                                                  return get_part_file(name, is_editor);
                                              });
        add_project_libraries(build);
        const auto& inputs = part_inputs_[build.output] = list_part_inputs(build);
        const auto cache_name = (build.is_debug ? "debug." : "release.") + library_ + "." + set.name;
        if(script_part_cache::get().load(cache_name, inputs, build.output, result_.warnings))
        {
            return true;
        }
        const auto first_warning = std::ptrdiff_t(result_.warnings.size());
        const auto explain = [&set](const std::vector<script_compilation_entry>&)
        {
            return fmt::format("The scripts of the package {} do not build. It has a script library of its own, so they "
                               "can use only the engine's scripts and those of the packages it depends on. To build them "
                               "with the project's scripts, turn off its Own Script Library in the Packages window, or "
                               "that of the package that needs it.",
                               set.name);
        };
        if(!compile_library(build, explain))
        {
            return false;
        }
        script_part_cache::get().store(cache_name,
                                       inputs,
                                       build.output,
                                       {result_.warnings.begin() + first_warning, result_.warnings.end()});
        return true;
    }

    /// The files the part is built from: its scripts, the engine's and the editor's libraries, and in place of a part
    /// this build made, which is new each time, the files that one is built from.
    auto list_part_inputs(const script_build& build) const -> std::vector<file_stamp>
    {
        std::vector<file_stamp> inputs;
        for(const auto& file : build.files)
        {
            inputs.push_back(make_file_stamp(file));
        }
        for(const auto& reference : build.references)
        {
            const auto part = part_inputs_.find(reference);
            if(part != part_inputs_.end())
            {
                inputs.insert(inputs.end(), part->second.begin(), part->second.end());
            }
            else
            {
                inputs.push_back(make_file_stamp(reference));
            }
        }
        return inputs;
    }

    auto build_own_scripts() -> bool
    {
        auto build = make_build(file_);
        std::set<fs::path> part_scripts;
        for(const auto& set : own_sets_)
        {
            const auto& scripts = set.get_scripts(is_editor_library());
            part_scripts.insert(scripts.begin(), scripts.end());
        }
        for(const auto& file : result_.files)
        {
            if(part_scripts.count(file) == 0)
            {
                build.files.emplace_back(file);
            }
        }
        if(build.files.empty())
        {
            build.files.push_back(write_empty_script());
        }
        for(const auto& reference : script_system::get_library_references(library_))
        {
            const auto files =
                script_system::get_library_files(fs::resolve_protocol(script_system::get_lib_compiled_key(reference)));
            build.references.insert(build.references.end(), files.begin(), files.end());
        }
        const auto parts = script_system::find_library_parts(file_);
        build.references.insert(build.references.end(), parts.begin(), parts.end());
        add_project_libraries(build);
        return compile_library(build,
                               [this](const std::vector<script_compilation_entry>& errors)
                               {
                                   return make_editor_scripts_hint(am_, library_, errors);
                               });
    }

    /// Compiles and weaves an assembly of the library. `explain` gives the sentence that follows the compiler's errors,
    /// empty for none.
    template<typename Explain>
    auto compile_library(const script_build& build, const Explain& explain) -> bool
    {
        auto built = build_script_files(build);
        result_.warnings.insert(result_.warnings.end(), built.warnings.begin(), built.warnings.end());
        if(!built.succeeded)
        {
            if(auto explanation = explain(built.errors); !explanation.empty())
            {
                built.errors.push_back({.msg = std::move(explanation)});
            }
            fail(std::move(built.errors));
            return false;
        }
        if(!weave_library(build))
        {
            fail({});
            return false;
        }
        return true;
    }

    /// The source of a library whose scripts are all in its parts: it has an assembly of its own all the same.
    auto write_empty_script() const -> fs::path
    {
        const auto file = file_.parent_path() / "empty.cs";
        std::ofstream stream(file);
        stream << "// The scripts of this library are all in its parts.\n";
        return file;
    }

    auto weave_library(const script_build& build) const -> bool
    {
        std::vector<std::string> reference_folders;
        for(const auto& reference : build.references)
        {
            reference_folders.push_back(reference.parent_path().string());
        }
        if(!dotnet::weave_assembly(build.output.string(), reference_folders))
        {
            APPLOG_ERROR("Failed internal call weaving of {0}", output_.string());
            return false;
        }
        return true;
    }

    auto install() -> bool
    {
        fs::error_code err;
        fs::create_directories(output_.parent_path(), err);
        if(!script_system::copy_compiled_lib(file_, output_))
        {
            APPLOG_ERROR("Could not move the built {0} into place.", output_.string());
            return false;
        }
        if(!install_project_libraries())
        {
            // The scripts do not load without what they were built against: the last good build stays in use.
            script_system::remove_compiled_lib(output_);
            fs::remove_all(script_system::get_plugin_folder(output_), err);
            fail({{.msg = "The scripts build, but a library they use could not be copied. The Console names it."}});
            return false;
        }
        return true;
    }

    void fail(std::vector<script_compilation_entry> errors)
    {
        result_.succeeded = false;
        result_.errors = std::move(errors);
    }

    void log_messages() const
    {
        for(const auto& error : result_.errors)
        {
            if(error.file.empty())
            {
                APPLOG_ERROR("{}", error.msg);
                continue;
            }
            APPLOG_ERROR_LOC(error.file.c_str(), error.line, "", error.msg);
        }
        if(result_.succeeded && library_ != "engine")
        {
            for(const auto& warning : result_.warnings)
            {
                APPLOG_WARNING_LOC(warning.file.c_str(), warning.line, "", warning.msg);
            }
        }
    }

    asset_manager& am_;
    const std::string& library_;
    const std::vector<script_set>& own_sets_;
    const fs::path& output_;
    uint32_t flags_{};
    /// The project's .NET and native libraries; none for a library of the engine or the editor.
    std::vector<project_library> libraries_;
    /// The library's file in the build's folder; its parts lie beside it.
    fs::path file_;
    /// What each part built so far was built from, by its file in the build's folder.
    std::map<fs::path, std::vector<file_stamp>> part_inputs_;
    script_compilation_result result_;
};
} // namespace

void script_set::add(const std::string& key, const fs::path& file)
{
    (is_editor_script_key(key) ? editor_scripts : game_scripts).push_back(file);
}

auto get_set_references(const script_set& set, bool is_editor, const script_set_file& get_file) -> std::vector<fs::path>
{
    const std::string library = is_editor ? PROJECT_EDITOR_SCRIPT_LIBRARY : "app";
    const auto project = script_system::get_library_protocol(library);
    std::vector<fs::path> references;
    for(const auto& reference : script_system::get_library_references(library))
    {
        if(script_system::get_library_protocol(reference) != project)
        {
            references.push_back(fs::resolve_protocol(script_system::get_lib_compiled_key(reference)));
        }
    }
    if(is_editor)
    {
        references.push_back(get_file(set.name, false));
    }
    for(const auto& name : set.references)
    {
        references.push_back(get_file(name, false));
        if(is_editor)
        {
            references.push_back(get_file(name, true));
        }
    }
    return references;
}

script_temp_folder::script_temp_folder(const std::string& prefix)
{
    fs::error_code err;
    path_ = fs::temp_directory_path(err) / (prefix + hpp::to_string(generate_uuid()));
    fs::create_directories(path_, err);
}

script_temp_folder::~script_temp_folder()
{
    fs::error_code err;
    fs::remove_all(path_, err);
}

auto build_script_library(asset_manager& am,
                          const std::string& library,
                          const std::vector<script_set>& own_sets,
                          const fs::path& output,
                          uint32_t flags) -> bool
{
    // One folder per build: every editor on the computer builds its libraries under the same temp folder, and two
    // building the same library name at once would load each other's assembly.
    const script_temp_folder folder("unravel-script-build-");
    return script_library_build(am, library, own_sets, output, flags, folder.get_path()).run();
}

} // namespace unravel::asset_compiler
