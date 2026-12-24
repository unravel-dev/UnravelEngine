#pragma once

#include <editor/editing/gizmo_settings.h>
#include <editor/editing/view_setup.h>
#include <engine/assets/asset_handle.h>
#include <engine/ecs/prefab.h>

#include <string>
#include <vector>

namespace unravel
{

/// A C# editor window of the project's editor scripts (EditorWindow) as the project keeps it between sessions.
struct script_window_state
{
    /// The window's type, by full name.
    std::string type_name;
    /// The title its tab shows.
    std::string title;
    /// Whether it is open.
    bool is_open{};
    /// Its public fields and properties, as the script member save writes them.
    std::string fields;
};

/// Per-project editor state persisted in app:/editor/.
/// Unlike deploy_settings (deployment config) or settings (runtime config),
/// this captures editor-only working state such as the last opened scene.
struct project_editor_settings
{
    struct scene_setup
    {
        asset_handle<scene_prefab> opened_scene;
    } scene;

    /// The settings profiles this user works with: the editor's choices, not the project's.
    struct profile_setup
    {
        /// The profile the Deploy window builds.
        std::string deploy_profile;
        /// The profile whose settings the editor runs with; empty: the project settings.
        std::string preview_profile;
    } profiles;

    /// The icons and gizmos of the Scene view as the user last set them on its toolbar, given to the editing manager
    /// when the project opens. What a tool changes for a capture never gets here.
    gizmo_setup gizmos;
    /// The Scene view's camera, tools and grid, given back when the project opens. The camera and the tools are taken
    /// when it closes, the grid as the user sets it.
    scene_view_setup scene_view;
    /// The Game view as the user last set it on its toolbar, given to the editing manager when the project opens.
    struct game_view_setup
    {
        /// The view draws the shapes and labels scripts draw (Gizmos.Draw*).
        bool show_gizmos{true};
    } game_view;
    /// The C# editor windows the project has opened: whether each is open, and its fields, which are kept while it
    /// is closed and while its type is gone.
    std::vector<script_window_state> script_windows;
};

} // namespace unravel
