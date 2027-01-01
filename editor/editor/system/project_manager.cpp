#include "project_manager.h"
#include "version/version.h"
#include <editor/assets/asset_watcher.h>
#include <editor/deploy/deploy_android.h>
#include <editor/deploy/deploy_pipeline.h>
#include <editor/events.h>
#include <editor/editing/editing_manager.h>
#include <editor/editing/editor_actions.h>
#include <editor/editing/thumbnail_manager.h>
#include <editor/imgui/integration/imgui_notify.h>
#include <asset_compiler/audio_compression.h>
#include <asset_compiler/mesh_defaults.h>
#include <asset_compiler/texture_target.h>
#include <deploy/meta/deploy_settings.hpp>
#include <editor/meta/project/project_editor_settings.hpp>
#include <editor/meta/project/project_info.hpp>
#include <editor/meta/settings/settings.hpp>
#include <editor/meta/system/project_manager.hpp>
#include <engine/ui/ecs/systems/ui_system.h>
#include <engine/animation/animation.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/ecs/ecs.h>
#include <engine/events.h>
#include <engine/meta/settings/settings.hpp>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/threading/threader.h>
#include <engine/loading_screen.h>
#include <engine/engine.h>
#include <engine/play_mode.h>
#include <engine/settings/boot_config.h>

// must be below all
#include <engine/assets/impl/asset_writer.h>

#include <uuid/generate_uuid.h>

#include <algorithm>
#include <filesystem/watcher.h>
#include <graphics/graphics.h>
#include <hpp/uuid.hpp>
#include <logging/logging.h>
#include <serialization/associative_archive.h>
#include <serialization/serialization.h>
#include <utility>

namespace unravel
{

namespace
{
fs::path app_deploy_cfg = "app:/deploy/deploy.cfg";
fs::path app_deploy_file = "deploy/deploy.cfg";
fs::path app_settings_cfg = "app:/settings/settings.cfg";
fs::path app_editor_cfg = "app:/editor/editor.cfg";
fs::path app_project_cfg = "app:/project.cfg";
fs::path editor_cfg = fs::persistent_path() / "unravel" / "editor.cfg";
fs::path agents_template_path = "editor:/data/project/AGENTS.template";
fs::path engine_rules_template_path = "editor:/data/project/UNRAVEL.template";
fs::path gitignore_template_path = "editor:/data/project/gitignore.template";

/// Copies a template into a project. The project works without these files, so a failure only warns.
auto copy_project_template(const fs::path& template_path, const fs::path& destination, fs::copy_options options) -> bool
{
    fs::error_code err;
    fs::copy_file(fs::resolve_protocol(template_path), destination, options, err);
    if(err)
    {
        APPLOG_WARNING("Failed to write {}: {}", destination.string(), err.message());
        return false;
    }
    return true;
}

/// The agent files of a project, written on every open. The engine owns .agents/UNRAVEL.md and keeps it current; the
/// user owns the AGENTS.md that points at it, so an existing one is left alone.
auto seed_project_agent_files(const fs::path& project_path) -> bool
{
    fs::error_code err;
    fs::create_directories(project_path / ".agents", err);
    // Projects from older engines still hold these rules in their root, under an engine-owned name.
    fs::remove(project_path / "UNRAVEL-AGENTS.md", err);
    const bool has_rules = copy_project_template(engine_rules_template_path, project_path / ".agents" / "UNRAVEL.md", fs::copy_options::overwrite_existing);
    const bool has_agents_file = copy_project_template(agents_template_path, project_path / "AGENTS.md", fs::copy_options::skip_existing);
    return has_rules && has_agents_file;
}

/// Writes what a new project's version control starts from.
void seed_version_control_files(const fs::path& project_path, project_version_control version_control)
{
    if(version_control == project_version_control::git)
    {
        copy_project_template(gitignore_template_path, project_path / ".gitignore", fs::copy_options::none);
    }
}

/// How the newest engine that opened a project compares with the running one, the commits since the release counting
/// (1.2.0-320 is newer than 1.2.0-319): any commit may change a file format. It decides both the question before an
/// open and the warning during it.
auto compare_project_engine(const project_info& info, const version::engine_version& running)
    -> project_manager::project_compat
{
    const auto& newest = info.engine_version_newest;
    if(newest == running)
    {
        return project_manager::project_compat::ok;
    }
    return is_from_newer_engine(newest, running) ? project_manager::project_compat::engine_newer
                                                 : project_manager::project_compat::engine_older;
}

/// Logs that a project is opened by another engine build than the newest one that opened it before.
void warn_about_project_engine(const project_info& info, const version::engine_version& running)
{
    const auto compat = compare_project_engine(info, running);
    if(compat == project_manager::project_compat::engine_newer)
    {
        APPLOG_WARNING("This project has been opened with a newer engine ({}) than this one ({}). Proceeding: scenes "
                       "and prefabs in formats this engine cannot read are refused when opened, and other files the "
                       "newer engine saved could load in part.",
                       info.engine_version_newest.to_string(),
                       running.to_string());
    }
    else if(compat == project_manager::project_compat::engine_older)
    {
        APPLOG_WARNING("This project has been opened only with older engines so far ({} < {}). Proceeding: data "
                       "loss is possible if the on-disk format has diverged.",
                       info.engine_version_newest.to_string(),
                       running.to_string());
    }
}

} // namespace

void project_manager::close_project(rtti::context& ctx)
{
    auto& ui_ev = ctx.get_cached<ui_events>();
    ui_ev.on_close_project.emit(ctx);
    deployment::clear_android_signing_passwords();

    if(has_open_project())
    {
        save_editor_settings();
        save_project_settings(ctx);
        save_deploy_settings();
        save_project_editor_settings();
        save_project_info();
        project_settings_ = {};
        deploy_settings_ = {};
        project_editor_settings_ = {};
        project_info_ = {};
        refused_scenes_.clear();
        profiles_.clear();
    }

    ctx.remove<settings>();

    auto& em = ctx.get_cached<editing_manager>();
    em.clear();

    auto& tm = ctx.get_cached<thumbnail_manager>();
    tm.clear_thumbnails();

    auto& ec = ctx.get_cached<ecs>();
    ec.unload_scene();

    auto& scr = ctx.get_cached<script_system>();
    scr.unload_app_domain();

    auto& ui = ctx.get_cached<ui_system>();
    ui.release_resources();

    set_name({});

    auto& aw = ctx.get_cached<asset_watcher>();
    aw.unwatch_assets(ctx, "app:/");
}

auto project_manager::open_project(rtti::context& ctx, const fs::path& project_path) -> bool
{
    // A running deploy reads the open project as it runs.
    if(deployment::is_deploy_running())
    {
        APPLOG_WARNING("A deploy is running; open {} once it finishes.", project_path.generic_string());
        return false;
    }
    fs::error_code err;
    if(!fs::exists(project_path, err))
    {
        APPLOG_ERROR("Project directory doesn't exist {0}", project_path.string());
        return false;
    }

    if(try_restart_for_boot_mismatch(ctx, project_path))
    {
        return true;
    }

    close_project(ctx);

    APPLOG_TRACE("Opening project directory {0}", project_path.string());

    fs::add_path_protocol("app", project_path);

    {
        fs::error_code err;
        fs::create_directories(fs::resolve_protocol(ex::get_data_directory("app")), err);
        fs::create_directories(fs::resolve_protocol(ex::get_compiled_directory("app")), err);
        fs::create_directories(fs::resolve_protocol(ex::get_meta_directory("app")), err);
        fs::create_directories(fs::resolve_protocol("app:/settings"), err);
        fs::create_directories(fs::resolve_protocol("app:/deploy"), err);
        fs::create_directories(fs::resolve_protocol("app:/editor"), err);

    }

    set_name(project_path.filename().string());

    save_editor_settings();

    editor_actions::generate_script_workspace();
    seed_project_agent_files(project_path);

    auto& ls = ctx.get_cached<loading_screen>();
    ls.begin_session("Opening project");
    // The first compiles need the project's texture, audio and model defaults. The full settings load needs the assets, so
    // the defaults are read on their own first.
    {
        settings::asset_settings assets{};
        load_asset_sections_from_file(fs::resolve_protocol(app_settings_cfg).string(), assets);
        apply_texture_defaults(assets.texture, false);
        apply_audio_defaults(assets.audio, false);
        apply_mesh_defaults(assets.mesh, false);
    }

    ls.begin_module("Project Assets");
    auto& aw = ctx.get_cached<asset_watcher>();
    aw.watch_assets(ctx, "app:/", true, [&ls](size_t completed, size_t total, const std::string& step, const std::string& item) -> void
    {
        ls.progress(completed, total, step, item);
    });

    auto& tm = ctx.get_cached<thumbnail_manager>();
    tm.set_cache_directory(fs::resolve_protocol("app:/editor/.cache/"));

    auto& scr = ctx.get_cached<script_system>();

    ls.begin_module("Scripting");
    scr.load_app_domain(ctx, true);

    ls.begin_module("Project Info");
    {
        // Load or create the project signature file.
        //
        // * No file on disk: legacy project (or freshly created). Stamp the
        //   current engine version in `created`, `opened` and `newest` and mint
        //   a fresh GUID. This is the backward-compatibility path - opening an
        //   older project simply writes a new `project.cfg` on the spot.
        //
        // * File present: `newest`, the newest engine that ever opened the
        //   project, is compared with the running one, commits since the
        //   release included. Another build logs a loud warning - on every
        //   open for a newer one, whose
        //   files stay on disk whichever engine opened the project last - but
        //   does NOT abort: the UI layer is expected to have already shown a
        //   confirmation modal via `inspect_project`. Headless/CLI opens
        //   intentionally proceed so automation is not blocked by this.
        //
        // `opened` becomes the running engine, and `newest` the newer of it and
        // the one on disk.
        const bool had_info_file = load_project_info();
        const auto current = version::get_current();
        if(!had_info_file)
        {
            project_info_.engine_version_created = current;
            project_info_.project_guid = hpp::to_string(generate_uuid());
            APPLOG_INFO("No project.cfg found - creating project signature "
                        "(engine {}, guid {}).",
                        current.to_string(),
                        project_info_.project_guid);
        }
        else
        {
            warn_about_project_engine(project_info_, current);
        }
        project_info_.engine_version_opened = current;
        project_info_.engine_version_newest = std::max(project_info_.engine_version_newest, current);
        save_project_info();
    }

    ls.begin_module("Project Settings");
    load_project_settings();
    load_deploy_settings();
    load_project_editor_settings();
    ctx.get_cached<editing_manager>().apply_gizmo_setup(project_editor_settings_.gizmos);
    ctx.get_cached<editing_manager>().show_game_view_gizmos = project_editor_settings_.game_view.show_gizmos;

    ls.begin_module("Profiles");
    load_profiles();
    save_deploy_settings();
    save_project_editor_settings();
    save_project_settings(ctx);

    ls.begin_module("Scene");

    auto opened_scene = project_editor_settings_.scene.opened_scene;
    auto startup_scene = project_settings_.standalone.startup_scene;
    refused_scenes_.clear();
    const auto open_project_scene = [this, &ctx](const asset_handle<scene_prefab>& scene) -> bool
    {
        std::string problem;
        const bool is_opened = editor_actions::open_scene_from_asset(ctx, scene, &problem);
        if(!problem.empty())
        {
            refused_scenes_.push_back(std::move(problem));
        }
        return is_opened;
    };

    bool scene_loaded = false;
    if(opened_scene)
    {
        ls.progress(0, 0, "Loading", opened_scene.id());
        scene_loaded = open_project_scene(opened_scene);
    }
    // The same scene again would only fail, or ask, again.
    if(!scene_loaded && startup_scene && startup_scene.uid() != opened_scene.uid())
    {
        ls.progress(0, 0, "Loading", startup_scene.id());
        scene_loaded = open_project_scene(startup_scene);
    }
    if(!scene_loaded)
    {
        editor_actions::new_scene(ctx);
    }

    auto& ev = ctx.get_cached<events>();
    ev.on_project_opened.emit(ctx);

    ls.end_session();
    return true;
}

void project_manager::load_project_settings()
{
    load_from_file(fs::resolve_protocol(app_settings_cfg).string(), project_settings_);
}

void project_manager::save_project_settings(rtti::context& ctx)
{
    asset_writer::atomic_save_to_file(fs::resolve_protocol(app_settings_cfg).string(), project_settings_);
    apply_texture_defaults(project_settings_.assets.texture, true);
    apply_audio_defaults(project_settings_.assets.audio, true);
    apply_mesh_defaults(project_settings_.assets.mesh, true);
    publish_settings(ctx);
}

void project_manager::publish_settings(rtti::context& ctx)
{
    const auto& preview = project_editor_settings_.profiles.preview_profile;
    hpp::optional<settings> resolved;
    if(!preview.empty())
    {
        resolved = profiles_.resolve_settings(preview, project_settings_);
    }
    ctx.add<settings>(resolved ? *resolved : project_settings_);
    // Play mode saves where the deployed player does, which is named after the project.
    const auto& app = ctx.get<settings>().app;
    engine::set_user_protocols(app.company, app.product.empty() ? get_name() : app.product);
}

void project_manager::apply_texture_defaults(const settings::asset_settings::texture_importer_settings& defaults, bool is_open)
{
    auto target = asset_compiler::get_editor_texture_target();
    const bool is_changed = target.defaults != defaults;
    target.platform = target_platform::desktop;
    target.family = asset_compiler::texture_compression_family::bc;
    target.defaults = defaults;
    asset_compiler::set_editor_texture_target(target);
    if(is_open && is_changed)
    {
        // The project's textures the defaults reach compile with the new ones.
        editor_actions::recompile_outdated_textures("app:/data");
    }
}

void project_manager::apply_audio_defaults(const settings::asset_settings::audio_importer_settings& defaults, bool is_open)
{
    const bool is_changed = asset_compiler::get_editor_audio_defaults() != defaults;
    asset_compiler::set_editor_audio_defaults(defaults);
    if(is_open && is_changed)
    {
        // The project's audio clips the default reaches compile with the new one.
        editor_actions::recompile_outdated_audio_clips("app:/data");
    }
}

void project_manager::apply_mesh_defaults(const settings::asset_settings::mesh_importer_settings& defaults, bool is_open)
{
    const bool is_changed = asset_compiler::get_editor_mesh_defaults() != defaults;
    asset_compiler::set_editor_mesh_defaults(defaults);
    if(is_open && is_changed)
    {
        // The project's models the defaults reach compile with the new ones.
        editor_actions::recompile_outdated_meshes("app:/data");
    }
}

void project_manager::load_profiles()
{
    auto& choices = project_editor_settings_.profiles;
    std::string migrated_profile;
    const auto warnings = profiles_.load(fs::resolve_protocol("app:/"), project_settings_, deploy_settings_, migrated_profile);
    for(const auto& warning : warnings)
    {
        APPLOG_WARNING("{}", warning);
    }
    if(!migrated_profile.empty())
    {
        choices.deploy_profile = migrated_profile;
    }
    if(profiles_.find(choices.deploy_profile) == nullptr)
    {
        choices.deploy_profile = profiles_.get_all().front().name;
    }
    if(!choices.preview_profile.empty() && profiles_.find(choices.preview_profile) == nullptr)
    {
        choices.preview_profile.clear();
    }
}

void project_manager::fix_profile_choices(rtti::context& ctx)
{
    auto& choices = project_editor_settings_.profiles;
    if(profiles_.find(choices.deploy_profile) == nullptr && !profiles_.get_all().empty())
    {
        choices.deploy_profile = profiles_.get_all().front().name;
    }
    if(!choices.preview_profile.empty() && profiles_.find(choices.preview_profile) == nullptr)
    {
        choices.preview_profile.clear();
    }
    save_project_editor_settings();
    publish_settings(ctx);
}

void project_manager::load_deploy_settings()
{
    load_from_file(fs::resolve_protocol(app_deploy_cfg).string(), deploy_settings_);

    if(deploy_settings_.deploy_location.empty())
    {
        deploy_settings_.deploy_location = DEFAULT_DEPLOY_LOCATION;
    }
}

auto project_manager::save_deploy_settings() -> bool
{
    // Saving would drop the settings from before profiles the file still holds without a backup.
    if(profiles_.has_unkept_legacy_settings())
    {
        APPLOG_WARNING("The deploy settings are not saved: deploy/deploy.cfg holds settings from before profiles that "
                       "could not be backed up. Copy the file aside, then open the project again.");
        return false;
    }
    if(!asset_writer::atomic_save_to_file(fs::resolve_protocol(app_deploy_cfg).string(), deploy_settings_))
    {
        APPLOG_WARNING("The deploy settings could not be written to deploy/deploy.cfg.");
        return false;
    }
    return true;
}

void project_manager::load_project_editor_settings()
{
    load_from_file(fs::resolve_protocol(app_editor_cfg).string(), project_editor_settings_);
}

void project_manager::save_project_editor_settings()
{
    asset_writer::atomic_save_to_file(fs::resolve_protocol(app_editor_cfg).string(), project_editor_settings_);
}

auto project_manager::load_project_info() -> bool
{
    project_info_ = {};
    return load_from_file(fs::resolve_protocol(app_project_cfg).string(), project_info_);
}

void project_manager::save_project_info()
{
    asset_writer::atomic_save_to_file(fs::resolve_protocol(app_project_cfg).string(), project_info_);
}

auto project_manager::get_project_editor_settings() -> project_editor_settings&
{
    return project_editor_settings_;
}

auto project_manager::get_project_info() -> project_info&
{
    return project_info_;
}

auto project_manager::get_project_info() const -> const project_info&
{
    return project_info_;
}

auto project_manager::inspect_project(const fs::path& project_path) const -> project_compat_report
{
    project_compat_report report;

    // We cannot rely on `app:/` here because the inspected project may not be
    // the one currently open; resolve the on-disk path directly instead.
    const fs::path info_path = project_path / "project.cfg";

    fs::error_code ec;
    if(!fs::exists(info_path, ec) || ec)
    {
        report.status = project_compat::no_info_file;
        return report;
    }

    if(!load_from_file(info_path.string(), report.on_disk))
    {
        // The file exists but failed to parse. Treat as legacy so we'll
        // rewrite it on open, but log - this is unusual and worth surfacing.
        APPLOG_WARNING("project.cfg at {} exists but could not be parsed. "
                       "It will be regenerated on open.",
                       info_path.string());
        report.status = project_compat::no_info_file;
        report.on_disk = {};
        return report;
    }

    report.status = compare_project_engine(report.on_disk, version::get_current());
    return report;
}

auto project_manager::get_refused_scenes() const -> const std::vector<std::string>&
{
    return refused_scenes_;
}

auto project_manager::can_create_project(const fs::path& project_path, std::string* error) const -> bool
{
    auto fail = [&](const std::string& message) -> bool
    {
        if(error)
        {
            *error = message;
        }
        return false;
    };
    if(!project_path.is_absolute())
    {
        return fail(fmt::format("Project path must be absolute: {}", project_path.generic_string()));
    }
    fs::error_code err;
    if(!fs::exists(project_path, err))
    {
        return true;
    }
    if(!fs::is_directory(project_path, err))
    {
        return fail(fmt::format("Project path exists and is not a directory: {}", project_path.generic_string()));
    }
    if(!fs::is_empty(project_path, err))
    {
        return fail(fmt::format("Project directory already exists and is not empty: {}", project_path.generic_string()));
    }
    return true;
}

auto project_manager::create_project(rtti::context& ctx,
                                     const fs::path& project_path,
                                     project_version_control version_control,
                                     std::string* error) -> bool
{
    auto fail = [&](const std::string& message) -> bool
    {
        APPLOG_ERROR("{}", message);
        if(error)
        {
            *error = message;
        }
        return false;
    };

    std::string refusal;
    if(!can_create_project(project_path, &refusal))
    {
        return fail(refusal);
    }
    fs::error_code err;
    fs::create_directories(project_path, err);

    if(err)
    {
        return fail(fmt::format("Failed to create project directory {}: {}", project_path.generic_string(), err.message()));
    }
    seed_version_control_files(project_path, version_control);

    // open_project points app:/ at the new folder only after closing the current project; pointing
    // it earlier made that close save the old project's files (its project.cfg, so its guid) here.
    if(!open_project(ctx, project_path))
    {
        return fail(fmt::format("Created {} but could not open it", project_path.generic_string()));
    }
    return true;
}

auto project_manager::regenerate_agent_files() -> bool
{
    if(!has_open_project())
    {
        APPLOG_WARNING("Cannot regenerate agent files: no project is open");
        return false;
    }
    const fs::path project_path = fs::resolve_protocol("app:/");
    return seed_project_agent_files(project_path);
}

void project_manager::add_recent_project(const fs::path& project_path)
{
    auto& recent_projects = editor_settings_.projects.recent_projects;
    if(std::find(recent_projects.begin(), recent_projects.end(), project_path) == recent_projects.end())
    {
        const auto position = recent_projects.empty() ? recent_projects.begin() : std::next(recent_projects.begin());
        recent_projects.insert(position, project_path);
    }
    save_editor_settings();
}

void project_manager::fixup_editor_settings_on_save()
{
    // fixup recent_projects
    if(has_open_project())
    {
        auto& rp = editor_settings_.projects.recent_projects;
        const std::string project_path = fs::resolve_protocol("app:/").generic_string();
        if(std::find(std::begin(rp), std::end(rp), project_path) == std::end(rp))
        {
            rp.push_back(project_path);
        }

        std::sort(std::begin(rp),
                  std::end(rp),
                  [](const auto& lhs_path, const auto& rhs_path)
                  {
                      fs::error_code ec;
                      auto lhs_time = fs::last_write_time(lhs_path / app_deploy_file, ec);
                      auto rhs_time = fs::last_write_time(rhs_path / app_deploy_file, ec);

                      return lhs_time > rhs_time;
                  });

        // The open project is the most recent one.
        rp.erase(std::remove(rp.begin(), rp.end(), project_path), rp.end());
        rp.insert(rp.begin(), project_path);
    }
}
void project_manager::fixup_editor_settings_on_load()
{
    fs::error_code err;

    // fixup recent_projects
    {
        auto& items = editor_settings_.projects.recent_projects;
        auto iter = std::begin(items);
        while(iter != items.end())
        {
            auto& item = *iter;

            if(!fs::exists(item, err))
            {
                iter = items.erase(iter);
            }
            else
            {
                ++iter;
            }
        }
    }
}

void project_manager::load_editor_settings()
{
    fs::error_code err;
    const fs::path config = editor_cfg;
    if(!fs::exists(config, err))
    {
        save_editor_settings();
    }
    else
    {
        APPLOG_INFO("Loading editor settings {}", config.string());
        if(load_from_file(config.string(), editor_settings_))
        {
            fixup_editor_settings_on_load();
        }
    }
}

void project_manager::save_editor_settings()
{
    fixup_editor_settings_on_save();

    fs::error_code err;
    fs::create_directories(editor_cfg.parent_path(), err);

    const fs::path config = editor_cfg;
    asset_writer::atomic_save_to_file(config.string(), editor_settings_);
}

void project_manager::prepare_restart(std::vector<std::string>& arguments)
{
    // Taken, so a restart that could not start leaves none pending.
    fs::path project_path = std::exchange(restart_project_, {});
    if(project_path.empty() && has_open_project())
    {
        project_path = fs::resolve_protocol("app:/");
    }
    if(project_path.empty())
    {
        return;
    }
    std::vector<std::string> filtered;
    filtered.reserve(arguments.size() + 2);
    for(std::size_t i = 0; i < arguments.size(); ++i)
    {
        const std::string& argument = arguments[i];
        if(argument == "-p" || argument == "--project")
        {
            if(i + 1 < arguments.size())
            {
                ++i;
            }
            continue;
        }
        if(argument.rfind("--project=", 0) == 0)
        {
            continue;
        }
        // Drop cold-boot CLI flags so the next process applies project boot settings.
        if(argument == "-r" || argument == "--renderer")
        {
            if(i + 1 < arguments.size())
            {
                ++i;
            }
            continue;
        }
        if(argument.rfind("--renderer=", 0) == 0)
        {
            continue;
        }
        filtered.push_back(argument);
    }
    filtered.emplace_back("-p");
    filtered.emplace_back(project_path.generic_string());
    arguments = std::move(filtered);
}

auto project_manager::resolve_project_cli_path(const std::string& project_arg) const -> fs::path
{
    if(project_arg.empty())
    {
        return {};
    }
    if(project_arg == "recent")
    {
        const auto& items = editor_settings_.projects.recent_projects;
        if(items.empty())
        {
            return {};
        }
        return fs::path(items.front());
    }
    return fs::path(project_arg);
}

void project_manager::prepare_boot_config(rtti::context& ctx, const cmd_line::parser& parser)
{
    boot_config project_hint{};
    std::string project_arg;
    if(parser.try_get("project", project_arg) && !project_arg.empty())
    {
        const fs::path project_path = resolve_project_cli_path(project_arg);
        if(!project_path.empty())
        {
            project_hint = peek_project_boot_config(project_path);
            APPLOG_INFO("Boot config from project {}: renderer={}",
                        project_path.string(),
                        preferred_renderer_to_string(project_hint.renderer));
        }
    }
    boot_config resolved = resolve_boot_config(parser, project_hint);
    // The inspector previews Video Clips through the GPU's video decoder.
    resolved.video_decode = true;
    if(ctx.has<boot_config>())
    {
        ctx.get<boot_config>() = resolved;
    }
    else
    {
        ctx.add<boot_config>(resolved);
    }
    APPLOG_INFO("Resolved boot config: renderer={} (cli={})",
                preferred_renderer_to_string(resolved.renderer),
                resolved.cli.renderer);
}

auto project_manager::try_restart_for_boot_mismatch(rtti::context& ctx, const fs::path& project_path) -> bool
{
    const fs::path settings_path = project_path / "settings" / "settings.cfg";
    fs::error_code err;
    if(!fs::exists(settings_path, err))
    {
        return false;
    }
    if(!ctx.has<boot_config>())
    {
        return false;
    }
    const boot_config project_boot = peek_project_boot_config(project_path);
    const boot_config& active = ctx.get<boot_config>();
    if(!boot_config_requires_restart(active, project_boot))
    {
        return false;
    }
    APPLOG_INFO("Project boot settings require restart (active renderer={}, project renderer={})",
                preferred_renderer_to_string(active.renderer),
                preferred_renderer_to_string(project_boot.renderer));
    restart_project_ = project_path;
    engine::request_restart();
    return true;
}

auto project_manager::get_name() const -> const std::string&
{
    return project_name_;
}

void project_manager::set_name(const std::string& name)
{
    project_name_ = name;
}

auto project_manager::get_settings() -> settings&
{
    return project_settings_;
}

auto project_manager::get_deploy_settings() -> deploy_settings&
{
    return deploy_settings_;
}

auto project_manager::get_editor_settings() -> editor_settings&
{
    return editor_settings_;
}

auto project_manager::has_open_project() const -> bool
{
    return !get_name().empty();
}

auto project_manager::get_profiles() const -> const deployment::project_profiles&
{
    return profiles_;
}

auto project_manager::get_deploy_profile() const -> const std::string&
{
    return project_editor_settings_.profiles.deploy_profile;
}

auto project_manager::set_deploy_profile(const std::string& name) -> deployment::result
{
    if(profiles_.find(name) == nullptr)
    {
        return deployment::result::failure(fmt::format("No profile named {}.", name));
    }
    project_editor_settings_.profiles.deploy_profile = name;
    save_project_editor_settings();
    return {};
}

auto project_manager::get_preview_profile() const -> const std::string&
{
    return project_editor_settings_.profiles.preview_profile;
}

auto project_manager::set_preview_profile(rtti::context& ctx, const std::string& name) -> deployment::result
{
    if(name == get_preview_profile())
    {
        return {};
    }
    if(ctx.get_cached<play_mode>().is_active())
    {
        return deployment::result::failure("Stop play mode first. The game keeps the settings it started with.");
    }
    if(!name.empty() && profiles_.find(name) == nullptr)
    {
        return deployment::result::failure(fmt::format("No profile named {}.", name));
    }
    project_editor_settings_.profiles.preview_profile = name;
    save_project_editor_settings();
    publish_settings(ctx);
    APPLOG_INFO("The editor runs with the settings of {}.", name.empty() ? std::string("the project") : "profile " + name);
    return {};
}

auto project_manager::get_profile_settings(const std::string& profile) const -> settings
{
    auto resolved = profiles_.resolve_settings(profile, project_settings_);
    return resolved ? *resolved : project_settings_;
}

auto project_manager::get_profile_deploy_settings(const std::string& profile) const -> hpp::optional<deploy_settings>
{
    auto resolved = profiles_.resolve_deploy(profile, deploy_settings_);
    if(resolved)
    {
        resolved->android_device = deploy_settings_.android_device;
    }
    return resolved;
}

auto project_manager::get_deploy_request() const -> deploy_settings
{
    if(auto resolved = get_profile_deploy_settings(get_deploy_profile()))
    {
        return *resolved;
    }
    return deploy_settings_;
}

auto project_manager::create_profile(rtti::context& ctx, const std::string& name, target_platform platform, const std::string& copy_from)
    -> deployment::result
{
    auto created = profiles_.create(name, platform, project_settings_, copy_from);
    fix_profile_choices(ctx);
    return created;
}

auto project_manager::rename_profile(rtti::context& ctx, const std::string& name, const std::string& new_name) -> deployment::result
{
    if(auto changeable = check_profiles_changeable(ctx); !changeable.is_ok())
    {
        return changeable;
    }
    auto renamed = profiles_.rename(name, new_name);
    if(!renamed.is_ok() || name == new_name)
    {
        return renamed;
    }
    deployment::remove_android_build_dir(name);
    auto& choices = project_editor_settings_.profiles;
    if(choices.deploy_profile == name)
    {
        choices.deploy_profile = new_name;
    }
    if(choices.preview_profile == name)
    {
        choices.preview_profile = new_name;
    }
    fix_profile_choices(ctx);
    return renamed;
}

auto project_manager::remove_profile(rtti::context& ctx, const std::string& name) -> deployment::result
{
    if(auto changeable = check_profiles_changeable(ctx); !changeable.is_ok())
    {
        return changeable;
    }
    auto removed = profiles_.remove(name);
    if(!removed.is_ok())
    {
        return removed;
    }
    deployment::remove_android_build_dir(name);
    fix_profile_choices(ctx);
    return removed;
}

auto project_manager::check_profiles_changeable(rtti::context& ctx) const -> deployment::result
{
    if(deployment::is_deploy_running())
    {
        return deployment::result::failure("A deploy is running. Rename or delete profiles once it finishes.");
    }
    if(ctx.get_cached<play_mode>().is_active())
    {
        return deployment::result::failure("Stop play mode first. The game keeps the settings it started with.");
    }
    return {};
}

auto project_manager::set_profile_android(rtti::context& ctx, const std::string& name, const android_deploy_settings& android)
    -> deployment::result
{
    auto changed = profiles_.set_android(name, android);
    publish_settings(ctx);
    return changed;
}

auto project_manager::set_profile_desktop(rtti::context& ctx, const std::string& name, const desktop_deploy_settings& desktop)
    -> deployment::result
{
    auto changed = profiles_.set_desktop(name, desktop);
    publish_settings(ctx);
    return changed;
}

auto project_manager::set_profile_web(rtti::context& ctx, const std::string& name, const web_deploy_settings& web)
    -> deployment::result
{
    auto changed = profiles_.set_web(name, web);
    publish_settings(ctx);
    return changed;
}

auto project_manager::override_profile_settings(rtti::context& ctx, const std::string& name, const settings& edited) -> deployment::result
{
    auto changed = profiles_.override_settings(name, project_settings_, edited);
    publish_settings(ctx);
    return changed;
}

auto project_manager::override_profile_settings(rtti::context& ctx,
                                                const std::string& name,
                                                const settings& before,
                                                const settings& edited) -> deployment::result
{
    auto changed = profiles_.override_settings(name, project_settings_, before, edited);
    publish_settings(ctx);
    return changed;
}

auto project_manager::override_profile_deploy(rtti::context& ctx, const std::string& name, const deploy_settings& edited)
    -> deployment::result
{
    auto changed = profiles_.override_deploy(name, deploy_settings_, edited);
    publish_settings(ctx);
    return changed;
}

auto project_manager::override_profile_deploy(rtti::context& ctx,
                                              const std::string& name,
                                              const deploy_settings& before,
                                              const deploy_settings& edited) -> deployment::result
{
    auto changed = profiles_.override_deploy(name, deploy_settings_, before, edited);
    publish_settings(ctx);
    return changed;
}

auto project_manager::revert_profile_settings(rtti::context& ctx, const std::string& name, hpp::string_view path) -> deployment::result
{
    auto reverted = profiles_.revert_settings(name, project_settings_, path);
    publish_settings(ctx);
    return reverted;
}

auto project_manager::revert_profile_deploy(rtti::context& ctx, const std::string& name, hpp::string_view path) -> deployment::result
{
    auto reverted = profiles_.revert_deploy(name, deploy_settings_, path);
    publish_settings(ctx);
    return reverted;
}

project_manager::project_manager(rtti::context& ctx, cmd_line::parser& parser)
{
    load_editor_settings();

    auto& scripting = ctx.get_cached<script_system>();
    scripting.set_debug_config(editor_settings_.debugger.ip,
                               editor_settings_.debugger.port,
                               editor_settings_.debugger.loglevel);

    auto& ev = ctx.get_cached<events>();
    ev.on_script_recompile.connect(sentinel_,
                                   -1000,
                                   [this](rtti::context& ctx, const std::string& protocol, uint64_t version)
                                   {
                                       if(protocol == "app" && has_open_project())
                                       {
                                           editor_actions::generate_script_workspace();
                                       }
                                   });

    parser.set_optional<std::string>("p", "project", "", "Project folder to open.");

}

auto project_manager::init(rtti::context& ctx, const cmd_line::parser& parser) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    is_started_ = true;

    std::string project;
    if(parser.try_get("project", project) && !project.empty())
    {
        const fs::path project_path = resolve_project_cli_path(project);
        if(!project_path.empty())
        {
            return open_project(ctx, project_path);
        }
    }

    return true;
}

auto project_manager::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    close_project(ctx);

    return true;
}

project_manager::~project_manager()
{
    if(is_started_)
    {
        save_editor_settings();
    }
}
} // namespace unravel
