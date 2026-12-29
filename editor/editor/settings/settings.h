#pragma once

#include <base/basetypes.hpp>
#include <filesystem/filesystem.h>
#include <string>

namespace unravel
{

struct editor_settings
{
    struct debugger_settings
    {
        std::string ip = "127.0.0.1";
        uint32_t port = 55555;
        uint32_t loglevel = 0;
    } debugger;

    struct external_tools_settings
    {
        /// The program scripts open in; empty: Visual Studio Code, where it is installed.
        fs::path script_editor;
        /// The arguments it starts with (script_editor::make_open_command); empty: the ones its name asks for.
        std::string script_editor_arguments;
        /// The steamcmd Upload to Steam runs; empty: the one on PATH.
        fs::path steamcmd_executable;
        /// The cloudflared a web profile's public link runs; empty: the one on PATH or where its installer puts it.
        fs::path cloudflared_executable;
    } external_tools;

    struct appearance_settings
    {
        /// The theme picked in the Style window, by its name; empty: the default one.
        std::string theme;
    } appearance;

    struct scripting_settings
    {
        /// Always enabled. Shown in the UI as a readonly checkbox.
        bool reload_app_domain = true;
        /// When true, also unload/load the engine domain on play-mode changes
        /// and script recompile (alongside the app domain).
        bool reload_engine_domain = false;
    } scripting;

    struct updates_settings
    {
        /// Whether the editor asks GitHub at start, at most every 6 hours, whether a newer build is published.
        /// Help > Check for Updates... asks either way.
        bool check_at_startup = true;
        /// Whether the editor reads the list of sample projects from GitHub at start, at most once a day, so the
        /// start page offers samples published after this editor.
        bool fetch_samples = true;
    } updates;

    struct projects_settings
    {
        std::vector<fs::path> recent_projects;
        /// The location picked for the sample downloaded last; empty before the first.
        fs::path sample_location;
    } projects;
};
} // namespace unravel
