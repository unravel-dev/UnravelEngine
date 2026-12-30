#include "package_actions.h"
#include "asset_actions.h"

#include <asset_compiler/asset_compiler.h>
#include <deploy/keys.h>
#include <editor/system/project_manager.h>
#include <engine/assets/asset_manager.h>
#include <engine/scripting/ecs/systems/script_system.h>

#include <filesystem/watcher.h>
#include <logging/logging.h>
#include <packages/package_libraries.h>

#include <algorithm>

namespace unravel::package_actions
{
namespace
{
constexpr const char* PACKAGES_STAGE_FOLDER = "package-import";

auto get_project_root() -> fs::path
{
    return fs::resolve_protocol("app:/");
}

/// The script components declared below the protocol `root`, by full name, with the asset key of each one's file.
auto list_components(rtti::context& ctx, const std::string& root) -> std::unordered_map<std::string, std::string>
{
    std::unordered_map<std::string, std::string> components;
    if(!ctx.has<script_system>())
    {
        return components;
    }
    const auto& scripts = ctx.get_cached<script_system>();
    for(const auto& type : scripts.get_all_scriptable_components())
    {
        const auto key = fs::convert_to_protocol(scripts.get_script_source_file(type)).generic_string();
        if(deployment::is_key_under(key, root))
        {
            components.emplace(type.get_fullname(), key);
        }
    }
    return components;
}

/// Builds the project's scripts again when the packages with libraries of their own, or what is in those, are no longer
/// `before` (packages::list_own_sets): no script changed then. The watcher queues the builds for scripts that did.
void queue_moved_script_builds(asset_manager& am, const std::vector<asset_compiler::script_set>& before)
{
    if(packages::list_own_sets(am) != before)
    {
        script_system::set_needs_recompile("app");
        script_system::set_needs_recompile(asset_compiler::PROJECT_EDITOR_SCRIPT_LIBRARY);
    }
}

/// Whether an import or a removal wrote or removed scripts or libraries, which queue the builds once the watcher knows them.
auto has_changed_code(const packages::install_result& result) -> bool
{
    return std::any_of(result.written_keys.begin(), result.written_keys.end(), &packages::is_code_key) ||
           std::any_of(result.removed_keys.begin(), result.removed_keys.end(), &packages::is_code_key);
}

/// Tells the watcher about files written or removed while it was paused.
void touch_keys(const std::vector<std::string>& keys)
{
    for(const auto& key : keys)
    {
        const auto file = fs::resolve_protocol(key);
        fs::error_code ec;
        if(fs::exists(file, ec))
        {
            fs::watcher::touch(file, false);
        }
        else
        {
            fs::watcher::touch(file.parent_path(), false);
        }
    }
}

auto make_hooks() -> packages::install_hooks
{
    packages::install_hooks hooks;
    hooks.move_to_trash = [](const std::vector<fs::path>& files, std::string& batch, std::string& err) -> bool
    {
        return asset_actions::move_to_trash(files, batch, &err);
    };
    hooks.restore_from_trash = [](const std::string& batch, std::string& err) -> bool
    {
        std::vector<fs::path> restored;
        return asset_actions::restore_from_trash(batch, restored, &err);
    };
    return hooks;
}
} // namespace

auto get_packages_folder() -> fs::path
{
    return packages::get_packages_folder(get_project_root());
}

auto make_project_view(rtti::context& ctx) -> packages::project_view
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& pm = ctx.get_cached<project_manager>();
    packages::project_view view;
    view.project_root = get_project_root();
    view.project_guid = pm.get_project_info().project_guid;
    view.database = am.get_database_snapshot("app:/");
    for(const auto& [uid, meta] : am.get_database_snapshot("engine:/"))
    {
        view.engine_uids.insert(uid);
    }
    view.engine_components = list_components(ctx, "engine:/");
    for(const auto& [name, key] : list_components(ctx, "app:/"))
    {
        view.project_components.insert(name);
    }
    view.engine = version::get_current();
    view.registry = load_registry(ctx, view.registry_error);
    return view;
}

auto make_export_source(rtti::context& ctx) -> packages::export_source
{
    packages::export_source source;
    source.content = deployment::make_project_content_source(ctx.get_cached<asset_manager>(),
                                                             ctx.get_cached<project_manager>().get_settings());
    source.engine_components = list_components(ctx, "engine:/");
    return source;
}

auto load_registry(rtti::context& ctx, std::string& err) -> packages::package_registry
{
    packages::package_registry registry;
    err.clear();
    if(!packages::load_registry(packages::get_registry_path(get_project_root()), registry, err))
    {
        APPLOG_ERROR("{}", err);
    }
    return registry;
}

auto install(rtti::context& ctx,
             const packages::package_archive& archive,
             const packages::import_plan& plan,
             const packages::project_view& project) -> packages::install_result
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto own_sets = packages::list_own_sets(am);
    packages::install_result result;
    const auto stage = fs::resolve_protocol("cache:/") / PACKAGES_STAGE_FOLDER;
    {
        // One batch, as an Import copies: the asset database sees every file with its .meta, never half of an
        // install, and the touches land before the scan that follows the pause.
        fs::watcher::scoped_pause pause;
        result = packages::install_package(archive, plan, project, stage, make_hooks());
        touch_keys(result.written_keys);
        touch_keys(result.removed_keys);
    }
    if(result.is_done)
    {
        if(!has_changed_code(result))
        {
            queue_moved_script_builds(am, own_sets);
        }
        APPLOG_INFO("Imported {} {}: {} file(s) written, {} kept, {} moved to the trash.",
                    plan.manifest.get_title(),
                    plan.manifest.version,
                    result.written_keys.size(),
                    result.kept_count,
                    result.removed_keys.size());
    }
    else
    {
        APPLOG_ERROR("Importing {} failed: {}", plan.manifest.get_title(), result.error);
    }
    return result;
}

auto remove(rtti::context& ctx, const packages::removal_plan& plan, const packages::project_view& project)
    -> packages::install_result
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto own_sets = packages::list_own_sets(am);
    packages::install_result result;
    {
        fs::watcher::scoped_pause pause;
        result = packages::remove_package(plan, project, make_hooks());
        touch_keys(result.removed_keys);
    }
    if(result.is_done)
    {
        if(!has_changed_code(result))
        {
            queue_moved_script_builds(am, own_sets);
        }
        APPLOG_INFO("Removed {}: {} file(s) moved to the trash, {} kept.",
                    plan.package.get_title(),
                    result.removed_keys.size(),
                    result.kept_count);
    }
    else
    {
        APPLOG_ERROR("Removing {} failed: {}", plan.package.get_title(), result.error);
    }
    return result;
}

auto save_definition(rtti::context& ctx, const std::string& root, const packages::package_manifest& definition, std::string& err)
    -> bool
{
    packages::package_manifest saved;
    saved.name = definition.name;
    saved.display_name = definition.display_name;
    saved.version = definition.version;
    saved.description = definition.description;
    saved.author = definition.author;
    saved.license = definition.license;
    saved.minimum_engine = definition.minimum_engine;
    saved.entry_scene = definition.entry_scene;
    saved.dependencies = definition.dependencies;
    saved.own_script_library = definition.own_script_library;
    saved.root = root;
    auto& am = ctx.get_cached<asset_manager>();
    const auto own_sets = packages::list_own_sets(am);
    if(!packages::save_manifest(packages::get_definition_path(get_project_root(), root), saved, err))
    {
        return false;
    }
    // The folder's own scripts follow its package.json: they build into its library here as they do for its users.
    queue_moved_script_builds(am, own_sets);
    return true;
}

auto set_own_library(rtti::context& ctx, const std::string& name, bool is_own, std::string& err) -> bool
{
    const auto project_root = get_project_root();
    auto registry = load_registry(ctx, err);
    if(!err.empty())
    {
        return false;
    }
    auto& am = ctx.get_cached<asset_manager>();
    const auto own_sets = packages::list_own_sets(am);
    const packages::project_packages project(project_root, registry, am.get_database_snapshot("app:/"));
    const auto* package = project.find(name);
    if(package == nullptr)
    {
        err = "The project does not have the package " + name + ".";
        return false;
    }
    if(!package->source_root.empty())
    {
        const auto file = packages::get_definition_path(project_root, package->source_root);
        packages::package_manifest definition;
        if(!packages::load_manifest(file, definition, err))
        {
            return false;
        }
        definition.own_script_library = is_own;
        if(!packages::save_manifest(file, definition, err))
        {
            return false;
        }
    }
    if(const auto* installed = registry.find(name))
    {
        auto changed = *installed;
        changed.own_script_library = is_own;
        registry.put(std::move(changed));
        if(!packages::save_registry(packages::get_registry_path(project_root), registry, err))
        {
            return false;
        }
    }
    queue_moved_script_builds(am, own_sets);
    return true;
}

auto is_package_file(const fs::path& file) -> bool
{
    return fs::make_path_key(file.extension().string()) == fs::make_path_key(packages::PACKAGE_EXTENSION);
}

} // namespace unravel::package_actions
