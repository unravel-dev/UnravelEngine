#include "settings.hpp"

#include <fstream>
#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

#include "logging/logging.h"
#include <serialization/types/array.hpp>
#include <serialization/types/vector.hpp>

namespace unravel
{

// Every path here is saved in UTF-8: a file with any other text does not load at all, and every setting in it is lost.
SAVE_INLINE(editor_settings::projects_settings)
{
    std::vector<std::string> recent_projects;
    recent_projects.reserve(obj.recent_projects.size());
    for(const auto& prj : obj.recent_projects)
    {
        recent_projects.emplace_back(fs::to_utf8_string(prj));
    }
    try_save(ar, ser20::make_nvp("recent_projects", recent_projects));
    try_save(ar, ser20::make_nvp("sample_location", fs::to_utf8_string(obj.sample_location)));
}

LOAD_INLINE(editor_settings::projects_settings)
{
    std::vector<std::string> recent_projects;

    try_load(ar, ser20::make_nvp("recent_projects", recent_projects));

    obj.recent_projects.reserve(recent_projects.size());
    for(const auto& prj : recent_projects)
    {
        obj.recent_projects.emplace_back(fs::from_utf8_string(prj));
    }

    std::string sample_location;
    if(try_load(ar, ser20::make_nvp("sample_location", sample_location)))
    {
        obj.sample_location = fs::from_utf8_string(sample_location);
    }
}

REFLECT_INLINE(editor_settings::external_tools_settings)
{
    entt::meta_factory<editor_settings::external_tools_settings>{}
        .type("external_tools_settings"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "external_tools_settings"},
            entt::attribute{"category", "EDITOR"},
            entt::attribute{"pretty_name", "External Tools"},
        })
        .data<&editor_settings::external_tools_settings::script_editor>("script_editor"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "script_editor"},
            entt::attribute{"pretty_name", "Script Editor"},
            entt::attribute{"tooltip",
                            "Full path to the program scripts open in, such as Visual Studio Code, Rider,\n"
                            "Visual Studio, Sublime Text or Notepad++.\n"
                            "Empty: Visual Studio Code, where it is installed."},
            entt::attribute{"type", "file"},
        })
        .data<&editor_settings::external_tools_settings::script_editor_arguments>("script_editor_arguments"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "script_editor_arguments"},
            entt::attribute{"pretty_name", "Script Editor Arguments"},
            entt::attribute{"tooltip",
                            "What the script editor starts with. {file} stands for the script, {line} for the line,\n"
                            "{project} for the project's folder, {csproj} for its C# project and {workspace} for its\n"
                            "Visual Studio Code workspace.\n"
                            "Empty: what opens the file at the line in the editors named above, and the file alone\n"
                            "in any other program."},
        })
        .data<&editor_settings::external_tools_settings::steamcmd_executable>("steamcmd_executable"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "steamcmd_executable"},
            entt::attribute{"pretty_name", "SteamCMD"},
            entt::attribute{"tooltip",
                            "Full path to steamcmd, which Upload to Steam runs: the one in the Steamworks\n"
                            "SDK (tools/ContentBuilder/builder) or Valve's standalone download.\n"
                            "Empty: the steamcmd on PATH."},
            entt::attribute{"type", "file"},
        })
        .data<&editor_settings::external_tools_settings::cloudflared_executable>("cloudflared_executable"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloudflared_executable"},
            entt::attribute{"pretty_name", "cloudflared"},
            entt::attribute{"tooltip",
                            "Full path to cloudflared, Cloudflare's tunnel tool, which a web profile's\n"
                            "Share Public Link runs.\n"
                            "Empty: the cloudflared on PATH, or where its installer puts it."},
            entt::attribute{"type", "file"},
        });
}

SAVE_INLINE(editor_settings::external_tools_settings)
{
    try_save(ar, ser20::make_nvp("script_editor", fs::to_utf8_string(obj.script_editor)));
    try_save(ar, ser20::make_nvp("script_editor_arguments", obj.script_editor_arguments));
    try_save(ar, ser20::make_nvp("steamcmd_executable", fs::to_utf8_string(obj.steamcmd_executable)));
    try_save(ar, ser20::make_nvp("cloudflared_executable", fs::to_utf8_string(obj.cloudflared_executable)));
}

LOAD_INLINE(editor_settings::external_tools_settings)
{
    std::string script_editor;
    // Settings that knew Visual Studio Code alone name its path "vscode_executable".
    if(try_load(ar, ser20::make_nvp("script_editor", script_editor)) ||
       try_load(ar, ser20::make_nvp("vscode_executable", script_editor)))
    {
        obj.script_editor = fs::from_utf8_string(script_editor);
    }
    try_load(ar, ser20::make_nvp("script_editor_arguments", obj.script_editor_arguments));
    std::string steamcmd_executable;
    if(try_load(ar, ser20::make_nvp("steamcmd_executable", steamcmd_executable)))
    {
        obj.steamcmd_executable = fs::from_utf8_string(steamcmd_executable);
    }
    std::string cloudflared_executable;
    if(try_load(ar, ser20::make_nvp("cloudflared_executable", cloudflared_executable)))
    {
        obj.cloudflared_executable = fs::from_utf8_string(cloudflared_executable);
    }
}

REFLECT_INLINE(editor_settings::debugger_settings)
{
    entt::meta_factory<editor_settings::debugger_settings>{}
        .type("debugger_settings"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "debugger_settings"},
            entt::attribute{"category", "EDITOR"},
            entt::attribute{"pretty_name", "Debugger"},
        })
        .data<&editor_settings::debugger_settings::ip>("ip"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "ip"},
            entt::attribute{"pretty_name", "Ip Address"},
            entt::attribute{"tooltip", "Ip address to await connections. Default(127.0.0.1)"},
        })
        .data<&editor_settings::debugger_settings::port>("port"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "port"},
            entt::attribute{"pretty_name", "Port"},
            entt::attribute{"tooltip", "Port to await connections. Default (55555)"},
        })
        .data<&editor_settings::debugger_settings::loglevel>("loglevel"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "loglevel"},
            entt::attribute{"pretty_name", "Log Level"},
        });
}

SAVE_INLINE(editor_settings::debugger_settings)
{
    try_save(ar, ser20::make_nvp("ip", obj.ip));
    try_save(ar, ser20::make_nvp("port", obj.port));
    try_save(ar, ser20::make_nvp("loglevel", obj.loglevel));
}

LOAD_INLINE(editor_settings::debugger_settings)
{
    try_load(ar, ser20::make_nvp("ip", obj.ip));
    try_load(ar, ser20::make_nvp("port", obj.port));
    try_load(ar, ser20::make_nvp("loglevel", obj.loglevel));
}

REFLECT_INLINE(editor_settings::scripting_settings)
{
    auto always_readonly = entt::property_predicate<bool>(
        [](const entt::meta_any&)
        {
            return true;
        });

    entt::meta_factory<editor_settings::scripting_settings>{}
        .type("scripting_settings"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "scripting_settings"},
            entt::attribute{"category", "EDITOR"},
            entt::attribute{"pretty_name", "Scripting"},
        })
        .data<&editor_settings::scripting_settings::reload_app_domain>("reload_app_domain"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "reload_app_domain"},
            entt::attribute{"pretty_name", "Reload App Domain"},
            entt::attribute{"tooltip", "Always reloads the app domain on play-mode changes and script recompile."},
            entt::attribute{"readonly_predicate", always_readonly},
        })
        .data<&editor_settings::scripting_settings::reload_engine_domain>("reload_engine_domain"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "reload_engine_domain"},
            entt::attribute{"pretty_name", "Reload Engine Domain"},
            entt::attribute{"tooltip",
                            "Also reload the engine domain on play-mode changes and script recompile. "
                            "Useful when iterating on engine C# scripts."},
        });
}

SAVE_INLINE(editor_settings::scripting_settings)
{
    try_save(ar, ser20::make_nvp("reload_app_domain", obj.reload_app_domain));
    try_save(ar, ser20::make_nvp("reload_engine_domain", obj.reload_engine_domain));
}

LOAD_INLINE(editor_settings::scripting_settings)
{
    try_load(ar, ser20::make_nvp("reload_app_domain", obj.reload_app_domain));
    try_load(ar, ser20::make_nvp("reload_engine_domain", obj.reload_engine_domain));
    obj.reload_app_domain = true;
}

REFLECT_INLINE(editor_settings::updates_settings)
{
    entt::meta_factory<editor_settings::updates_settings>{}
        .type("updates_settings"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "updates_settings"},
            entt::attribute{"category", "EDITOR"},
            entt::attribute{"pretty_name", "Updates"},
        })
        .data<&editor_settings::updates_settings::check_at_startup>("check_at_startup"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "check_at_startup"},
            entt::attribute{"pretty_name", "Check at Startup"},
            entt::attribute{"tooltip",
                            "Asks GitHub at most every 6 hours whether a newer build of the editor is published. "
                            "Nothing about you or this computer is sent. Help > Check for Updates... works either way."},
        })
        .data<&editor_settings::updates_settings::fetch_samples>("fetch_samples"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "fetch_samples"},
            entt::attribute{"pretty_name", "Look for New Samples"},
            entt::attribute{"tooltip",
                            "Reads the list of sample projects from GitHub at most once a day, so the start page "
                            "offers samples published after this editor. Nothing about you or this computer is sent."},
        });
}

SAVE_INLINE(editor_settings::updates_settings)
{
    try_save(ar, ser20::make_nvp("check_at_startup", obj.check_at_startup));
    try_save(ar, ser20::make_nvp("fetch_samples", obj.fetch_samples));
}

LOAD_INLINE(editor_settings::updates_settings)
{
    try_load(ar, ser20::make_nvp("check_at_startup", obj.check_at_startup));
    try_load(ar, ser20::make_nvp("fetch_samples", obj.fetch_samples));
}

REFLECT(editor_settings)
{
    entt::meta_factory<editor_settings>{}
        .type("editor_settings"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "editor_settings"},
            entt::attribute{"category", "EDITOR"},
            entt::attribute{"pretty_name", "Editor Settings"},
        })
        .data<&editor_settings::debugger>("debugger"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "debugger"},
            entt::attribute{"pretty_name", "Debugger"},
            entt::attribute{"tooltip", "Where the editor waits for a script debugger to connect."},
        })
        .data<&editor_settings::external_tools>("external_tools"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "external_tools"},
            entt::attribute{"pretty_name", "External Tools"},
            entt::attribute{"tooltip", "The programs the editor starts for scripts, uploads and public links."},
        })
        .data<&editor_settings::scripting>("scripting"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "scripting"},
            entt::attribute{"pretty_name", "Scripting"},
            entt::attribute{"tooltip", "Script domain reload behaviour."},
        })
        .data<&editor_settings::updates>("updates"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "updates"},
            entt::attribute{"pretty_name", "Updates"},
            entt::attribute{"tooltip", "Whether the editor looks for a newer build at start."},
        });
}

SAVE_INLINE(editor_settings::appearance_settings)
{
    try_save(ar, ser20::make_nvp("theme", obj.theme));
}

LOAD_INLINE(editor_settings::appearance_settings)
{
    try_load(ar, ser20::make_nvp("theme", obj.theme));
}

SAVE(editor_settings)
{
    try_save(ar, ser20::make_nvp("debugger", obj.debugger));
    try_save(ar, ser20::make_nvp("external_tools", obj.external_tools));
    try_save(ar, ser20::make_nvp("appearance", obj.appearance));
    try_save(ar, ser20::make_nvp("scripting", obj.scripting));
    try_save(ar, ser20::make_nvp("updates", obj.updates));
    try_save(ar, ser20::make_nvp("projects", obj.projects));
}
SAVE_INSTANTIATE(editor_settings, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(editor_settings, ser20::oarchive_binary_t);

LOAD(editor_settings)
{
    try_load(ar, ser20::make_nvp("debugger", obj.debugger));
    try_load(ar, ser20::make_nvp("external_tools", obj.external_tools));
    try_load(ar, ser20::make_nvp("appearance", obj.appearance));
    try_load(ar, ser20::make_nvp("scripting", obj.scripting));
    try_load(ar, ser20::make_nvp("updates", obj.updates));
    try_load(ar, ser20::make_nvp("projects", obj.projects));
}
LOAD_INSTANTIATE(editor_settings, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(editor_settings, ser20::iarchive_binary_t);

void save_to_file(const std::string& absolute_path, const editor_settings& obj)
{
    std::ofstream stream(absolute_path);
    if(stream.good())
    {
        try
        {
            auto ar = ser20::create_oarchive_associative(stream);
            try_save(ar, ser20::make_nvp("settings", obj));
        }
        catch(const std::exception& e)
        {
            APPLOG_WARNING("Failed to load config file {}", absolute_path);
        }
    }
}

void save_to_file_bin(const std::string& absolute_path, const editor_settings& obj)
{
    std::ofstream stream(absolute_path, std::ios::binary);
    if(stream.good())
    {
        try
        {
            serialization::write_binary(stream, [&](auto& ar) { return try_save(ar, ser20::make_nvp("settings", obj)); });
        }
        catch(const std::exception& e)
        {
            APPLOG_WARNING("Failed to load config file {}", absolute_path);
        }
    }
}

auto load_from_file(const std::string& absolute_path, editor_settings& obj) -> bool
{
    std::ifstream stream(absolute_path);
    if(stream.good())
    {
        try
        {
            auto ar = ser20::create_iarchive_associative(stream);
            return try_load(ar, ser20::make_nvp("settings", obj));
        }
        catch(const std::exception& e)
        {
            APPLOG_WARNING("Failed to load config file {}", absolute_path);
        }
    }

    return false;
}

auto load_from_file_bin(const std::string& absolute_path, editor_settings& obj) -> bool
{
    std::ifstream stream(absolute_path, std::ios::binary);
    if(stream.good())
    {
        try
        {
            return serialization::read_binary(stream, [&](auto& ar) { return try_load(ar, ser20::make_nvp("settings", obj)); });
        }
        catch(const std::exception& e)
        {
            APPLOG_WARNING("Failed to load config file {}", absolute_path);
        }
    }

    return false;
}
} // namespace unravel
