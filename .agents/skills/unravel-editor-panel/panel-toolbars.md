# Panel toolbars

`panel_toolbar` (`editor/editor/hub/panels/panel_toolbar.h`) gives every panel toolbar the same
look and input rules; the header documents each container and item. Read this before adding an
item, a bar or a strip.

## Containers

- A bar (`begin_bar`) floats over a viewport, a strip (`begin_strip`) is docked at the top of a
  panel or of the editor (the header, `strip_style::flat`). Every bar is a child window, so
  clicks never reach picking, drag selection or ImGuizmo below. `end_bar()` hands the keyboard
  focus back to the panel, so viewport shortcuts (W/E/R/F) keep working after a toolbar click.
- `begin_overlay(id, top_right, width, max_height)` sizes its height to the content one frame
  late; a card anchored to a bottom corner takes `begin_overlay(id, rect)`.
- Only the header has a menu bar. `panel_base` asks for one by default, so a panel with a strip
  or bars overrides `get_window_flags()`. A horizontal `MenuItem` is wider than `CalcTextSize`
  of its label.

## Items

- Pass `width_text` for any label that changes (FPS, state names, a dropdown face showing the
  current value): an anchored bar is placed from last frame's width and jitters otherwise.
- `align_center()` comes before `align_right()`, each once per strip.

## Input rules

- Dropdowns open on a press and on nothing else, never on hover.
- An open popup shields what lies under it. A press on another dropdown while one is open
  switches in one click: `take_press_blocked_by_dropdown` (`panel_toolbar.cpp`) hands the press
  over and claims the hover, or the bar's click blocker and the end-of-frame click on empty
  space take the same press and close the new popup.
- Debug dropdown and focus problems with ImGui's event log (`DebugLogFlags` `EventPopup`,
  `EventFocus`, `EventActiveId`) before changing input code.

## Floating bars: scene and game

- Both viewports pick full, compact (icons only) or stacked bars with `update_layout`. An
  overlay that shares the top edge starts below `panel_toolbar::get_rows_extent(rows)`.
- Gizmos split button (`editor/editor/hub/panels/scene_panel/gizmos_menu.cpp`): a new gizmo flag
  is a `ROWS` entry or a detail of one and gets a line in the serialize of
  `editor/editor/meta/project/project_editor_settings.cpp`. A new icon type goes in
  `billboard_components`, `billboard_gizmos::is_shown`, `ROWS` and
  `thumbnail_manager::get_gizmo_icon` (an icon in `editor_data/data/icons/` with its `.meta` and
  compiled asset); a `shows_billboard` overload leaves out objects of the type that draw none.
- The gizmo settings live in `editing_manager` while a project is open, and a change on the
  toolbar also goes to `app:/editor/editor.cfg`. `viewport_set_overlays` (MCP) changes only the
  live values, so a capture is never saved.
- While the game plays, the Game panel's bar fades out and is not submitted: an invisible bar
  would eat the game's clicks. The pointer at the top edge or an open dropdown brings it back
  (`update_toolbar_visibility`), and `viewport_stats_overlay::draw_toolbar_readout` keeps the
  frame rate in the place its toggle shows it.
- Items both viewports share live in their own module with a `draw_toolbar_*` function:
  `view_render_scale`, `viewport_resolution`, `visualization_menu`, `viewport_stats_overlay`.
- A popup whose content fills its height (the entity inspector in the camera popup) needs an
  explicit size, not auto-resize; a `SetNextWindowSize*` right before `begin_dropdown` reaches
  the popup.

## Handles over the Scene view

The points of a selected Line or Nav Link (`update_line_point_edit` in `scene_panel.cpp`) are the
model for handles the view draws itself.

- They are drawn into the window's draw list and hit by hand before the view reads its clicks.
  An ImGui item there would become the last item, which the view's drop target and click
  selection read, and could grow the window past the image.
- A hovered handle keeps the click from the pick, the selection rectangle and the entity's gizmo
  (`is_line_point_engaged`, `ImGuizmo::Enable`). The press that picks it moves nothing
  (`line_point_edit::holds_press`), or the click's jitter becomes a drag.
- An edit is one undoable action that restores the prefab override it recorded
  (`entity_set_line_points_action_t`). The state lives in the panel, not in a file global.
