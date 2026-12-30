---
name: unravel-editor-panel
description: >-
  UnravelEngine editor UI in ImGui: panels, docking, toolbars, the start page, inspectors,
  property rows, gizmos, selection, editing actions and undo. Use when adding or changing a
  panel, toolbar, inspector, meta attribute for the inspector, gizmo or undoable edit, fixing
  ImGui layout, input, focus or ID bugs, or writing editor UI text.
---

# Unravel editor panels

The editor's ImGui layer and its editing model. Owns `editor/editor/hub/` (hub, start page,
panels), `editor/editor/imgui/` (ImGui integration, theme, loading page) and
`editor/editor/editing/` (`editing_manager`, actions, picking, thumbnails). Inside those
folders other skills own their areas: the material graph panel (`unravel-materials`), the
animation panel (`unravel-animation`), the navigation panel (`unravel-navigation`), the
profiler panel (`unravel-debugging`), the MCP window (`unravel-editor-mcp`), prefab editing and
override paths (`unravel-prefabs`).

## Gotchas

### Editing and undo

- An action that changes only editor state (opens a project or prefab, selects, starts a
  rename, moves the editor camera, writes a file) is an `untracked_editor_state_action_t` or
  `tracked_editor_state_action_t`, or overrides `modifies_scene_content()` to return false:
  the default true marks the scene or prefab unsaved.
- An inspector edits the value it is handed and returns `inspect_result`; `inspect_property`
  writes it through the proxy and records the undo step and the prefab override. Writing the
  live object from inside an inspector bypasses both. Edits that must stay out of undo run in
  `inspect_without_undo_scope`.
- Undo steps are named after their proxy; undo and redo highlight and scroll to the row whose
  proxy carries the same name (`make_property_proxy_name`), so a row built by hand names its
  proxy the same way and calls `focus_row_on_undo_redo` right after its value: the frame goes
  around the last item drawn. A step named after a whole list or slot frames all of it.
- A drag is one undo step: actions merge while the `merge_session` epoch in
  `editing_manager.cpp` is unchanged (it advances on mouse press, release and focus loss),
  through `is_mergeable` / `merge_with`. A merge keeps the earliest undo state.
- Several dependent edits that make one undo step go in a `sequence_action_t`
  (`composite_action.h`). A function other callers may group exposes an
  `add_..._step(sequence)` beside the call that runs it alone
  (`editor_actions::add_post_process_material_step`).
- Recording an edit for undo costs in proportion to what the edit touches, never to the scene's
  size (user rule): save an entity or component the first time the edit reaches it and compare
  only those after. A save or compare of the whole scene is a developer check.
- Script code run as an editor edit records through `record_scene_changes`
  (`editing/actions/scene_changes_action.h`): one undo step from what the code reached, marking
  prefab overrides as the Inspector's own actions do.
- Editor code that rewrites scene content returns while `play_mode::is_active()`: the game scene
  drops play-time edits at play end. Play start, play end and a recompile of engine or project
  scripts reload every scene into new entities, so handles kept into any scene go stale
  (`unravel-ecs-component`, "Scenes").
- Editor timers, highlights and ImGui's `DeltaTime` use `frame_times::real`; the game clocks
  stop while paused and scale with the time scale.
- An action that destroys entities in its own do or undo drops them from the selection with
  `editing_manager::forget_entities`, and one that selects what it made uses
  `select_within_step`: `select` / `unselect` record undo steps of their own.
- `load_component_state` of a transform puts back its local transform and active flag only
  (`get_component_state_paths`): its parent and children loaded alone reparent the entity to
  an entity made for the purpose.
- A click with Shift selects a range through `editing_manager::select_range`, which takes the panel's
  shown objects in order; the range starts at the selection's anchor, the object last clicked without
  Shift. Selecting many at once is one `select_objects` call, one undo step.
- A context menu, a shortcut or a drop acts on the whole selection when the row it started from is
  selected, else on that row alone: entities come from `editor_actions::get_action_entities` (a drag's from
  `get_dragged_entities`, without what moves along with a parent), entries of the Content Browser from
  `get_action_entries`. Several assets dropped into a scene go through one `queue_create_from_assets`,
  one undo step.
- A search never changes the selection, so the Inspector keeps what it shows while the user looks for
  something to drop into it. What it hides in the Content Browser is left out of the actions instead
  (`get_selected_entries`).
- Copy, cut, paste and duplicate of entities go through `entity_clipboard`; of components and
  property values through `component_clipboard`. The panels, the Edit menu and MCP share them,
  and the text document they hold (`clipboard_document`) outlives play and recompiles.

### Inspectors

- A walk over reflected properties (search, filters, counts) stops where drawing stops: at a
  type with its own inspector and at enums. EnTT registers an enum's enumerators as data of
  the enum type, each a value of the enum again, so recursing into them fans out.
- A row's override gutter is drawn in `property_layout::pop_layout`: pop the layout before
  popping the prefab override segment, or the row loses its mark.
- Asset fields and asset inspectors read with `try_get()`; `is_ready()` never starts a load.
  A thumbnail request (`asset_picker::make_preview`) is what starts loading an asset nothing
  else uses.
- `asset_manager::get_assets_with_predicate` returns the empty handle first: that is the
  picker's None tile; do not add another.
- An asset shown as a tile is the content browser's card: `draw_content_card` with a
  `content_card_view` (`content_browser_item.h`). One picker, `asset_picker::draw_window`,
  serves every asset field and the deploy window's scene list.
- What an inspector says about a value goes on that value's row, never only at the top of the
  component, where nobody looks. The component's inspector fills a `row_notes` before it draws
  its properties, with `row_notes::draw_summary` under the component's status; `inspector.h` says
  which rows show notes and how a sub-object's rows are named. Never give the sub-object's type
  an inspector of its own for a note: it leaves the generic drawing, search and titles.
- An asset row that only some assets suit gives its picker a fit rule
  (`row_notes::set_fit_rule`). The rule is asked for every entry each frame the picker is open,
  so it reads with `try_get()`.
- Read only is a scope, `ImGui::PushReadonly(true)`, that every row drawn through
  `inspect_property` or `inspect_var` follows. Of ImGui's own widgets only sliders, drags and
  text inputs do: a button, combo, checkbox or custom widget an inspector draws itself goes
  inside `ImGui::BeginDisabled(ImGui::IsReadonly())`. What a read-only view still lets the user
  do (open the asset, play a clip) goes inside `ImGui::PushReadonlyExempt()`. What holds for the
  whole object goes above its rows in `draw_inspector_banner`.
- A value that does not survive save and reload is usually missing from the component's
  `SAVE` body; read it before changing the inspector.
- With several entities selected the Inspector draws the one selected last, and
  `add_property_action` carries each component or script row's edit to the others
  (`multi_edit.h`). An inspector that writes a component without it edits the drawn entity alone.
- A slot names a script within its own entity only. The script of another entity it stands for
  is the one of its type at the same place among that type's (`identify_script`, `find_script` in
  `script_component.h`): an edit that reaches scripts across a selection goes through them. A
  script command runs on every script of its type instead.
- A row's path is the segments pushed through `prefab_override_context::push_segment` from the
  component down, and it names the property as the component's saved document does: multi-edit
  compares, loads and records overrides by it. An element joins its array without a separator
  (`material_instances[0]/roughness`), also in a path recorded outside the Inspector
  (`prefab_override_context::mark_path_changed`). A scope that renames the path
  (`paired_element_path_scope`) renames `row_segments` too, and a row drawn by name gives its
  path with `property_layout::set_mixed_path`.
- A drag field calls `multi_edit::note_drag_change` when it changes; without it a drag gives
  every selected entity the drawn value instead of moving each by the same amount. A drag field
  whose value is saved in other numbers (a rotation in degrees, saved as a quaternion) also calls
  `multi_edit::note_drag_replaces_value`: offsets of the saved numbers mean nothing.
- Lists across the selection keep their own lengths; only an edit that adds or removes elements
  gives every entity the drawn list (`edit_carrier` in `multi_edit.cpp`). A script's dictionary is
  carried whole.

### ImGui conventions

- Colors come from the theme: the accent from `imgui_style::get_accent_color()`, muted text
  from `imgui_style::get_muted_text_color()`. `ImGuiCol_TabSelected` is the theme's window
  color, not the accent.
- Icon glyphs are merged into the Regular, SemiBold, Bold and ExtraBold fonts only
  (`editor/editor/imgui/integration/imgui.cpp`); an icon drawn in Medium, Light, Black or Mono
  shows `?`.
- An icon-only button in a row is `ImGui::IconButton(id, icon, tooltip)`: a label-less square
  button of the frame's height with the glyph drawn by `ImGui::RenderIconCentered` at its
  center; as a button label the glyph sits off center. In a rect of your own it is
  `container_widgets::draw_icon_button`. Look for the helper the editor already uses for a widget
  before drawing one.
- A button narrower than its label plus `2 * FramePadding.x` needs `FramePadding.x` pushed to
  0, or ImGui draws the label from the left of the remaining room.
- Icons at a pixel size: `ImGui::PushWindowFontScale(size / ImGui::GetFontSize())`, never
  `PushFont(font, pixels)`, which applies the UI scale a second time.
- A child with `ImGuiChildFlags_Borders` gets `WindowPadding` only while the theme's
  `ChildBorderSize` is not 0. Size its content from inside (`GetContentRegionAvail`), never
  from the parent's width, or push the padding the layout assumes before `BeginChild`.
  Sizes are in font units, not pixels.
- A fixed-height host of stacked children (the header: menu bar and toolbar strip) counts
  `ItemSpacing.y` between them or pulls the cursor back by it; otherwise the last child is
  pushed down and cropped.
- Style pushed for a `Begin` / `BeginChild` is popped right after it: left on the stack, every
  tooltip, popup and child of the content inherits it. A push inside a `Begin` / `End` scope
  popped after the `End` fails ImGui's stack check, shown as a red outline around the window.
- Never test a raw rectangle for input without checking `HoveredWindow`: it reaches through
  popups. Dropdowns open on a press only ([panel-toolbars.md](panel-toolbars.md)).
- A camera counts screen points in pixels of its own viewport, and a view's image can sit
  anywhere in the window and show that viewport scaled. Every point between the window (the
  mouse, a selection rectangle, a draw list) and a camera goes through the view's
  `viewport_image` (`editor/editor/hub/panels/viewport_image.h`).
- An item laid over a tree node with `ImGuiTreeNodeFlags_AllowOverlap` gets the hover only
  when it is submitted after the node (`TableSetColumnIndex` can go back to an earlier
  column).
- A tool that uses Alt claims it with `ImGui::SetKeyOwner(ImGuiMod_Alt, id)` while active:
  with keyboard navigation on, an Alt release otherwise toggles the menu layer
  (`scene_panel.cpp`, orbit).
- A typed number changes its value with every key: `beginFrame` (`imgui.cpp`) turns on
  `ImGuiItemFlags_LiveEditOnInputScalar` for the whole editor. A field whose value applies only
  once it is left pushes that flag false around itself, or keeps the typed value and commits it on
  `IsItemDeactivatedAfterEdit` (`audit_panel_rules.cpp`); `ImGuiInputTextFlags_EnterReturnsTrue`
  misses a field left with Tab or a click.
- Rectangles that share an edge at a computed position are filled with
  `ImGui::AddRectFilledSnapped`, or their positions are rounded once with `ImRoundSigned` when an
  outline or a line follows the same edge: `AddRectFilled` softens an edge between two pixels, and
  a line of the background shows where two of them meet.
- An outline (`AddRect`, `AddCircle`) lies inside the shape it is given. A ring that another shape
  must line up with (an arc, a second ring of another thickness) takes `ImDrawFlags_StrokeCenter`.
- Inside `BeginGroup`, `SameLine(x)` adds the group's offset to `x`, so
  `SameLine(GetCursorPosX() + ...)` lands too far right: right-align by screen position.
- `ImStricmp` returns `str2 - str1`, the opposite sign of `strcmp`; sort case-insensitively
  with `std::lexicographical_compare` over lowered characters.
- The view name in `panels_defs.h` is the ImGui window name: `imgui.ini` and the saved layouts
  key the panel's dock place by it, so renaming it loses that place everywhere.
- File-local names another file may also use get a feature prefix (`CONSOLE_*`, `CONTENT_*`,
  `SCENE_TOOLBAR_*`), and helpers of new files in `editor/editor/imgui/` and
  `editor/editor/system/` sit in a `<file>_detail` namespace (unity batches, AGENTS.md). A
  wrapper namespace with a `using namespace` at `unravel` scope isolates nothing.
- A foldout header with a button on it is a `CollapsingHeader("##...")` with title and button
  drawn over it (`draw_component_header`), never a label padded with spaces.

### UI text

- The full-sentence rule (AGENTS.md) also covers notes under a field and the meta `"tooltip"`
  attribute. MCP tool descriptions are for agents and keep their own style.
- A value names the choice in a word or two (`Default Desktop`, `Copy of Android`); the
  explanation goes in a note under the field or a tooltip.

### Windows, loading, pages

- Renderer state derived from the window (surface size, backbuffer) is polled every frame,
  loading frames included (`imgui_interface::render_loading_frame` calls
  `renderer::sync_main_surface`): hosts consume window events before the renderer sees them.
- Every full-window ImGui window pins itself to the main viewport with
  `ImGui::SetNextWindowViewport` (`dockspace.cpp`), or it can open as an OS window of its own.
- New full-window pages draw on `screen_card`; start page views go in their own
  `editor/editor/hub/start_page/start_page_*.cpp`.
- The Game panel sets `rendering_system`'s game view device only while it shows a device
  preset (`game_panel::apply_view_size`); the UI dp ratio and the scripts' screen follow that
  device, otherwise the editor window's display scale.
- A phone or tablet preset makes the game behave as that device at every render size, a forced
  capture size included (user rule): never fall back to a desktop because the size differs.
  Play start sets the device before the scripts start (`game_panel::on_play_before_begin`).

## How it works

- `imgui_panels` (`editor/editor/hub/panels/panel.h`) constructs every panel, forwards the frame
  events to the viewport panels and draws all of them from `on_frame_ui_render` (the editor's
  `ui_events`, `editor/editor/events.h`), then the C# editor windows
  (`editor_script_system::draw_windows`, skill `unravel-scripting`), each named
  `<title>###<type>` so a new title keeps its dock place. While a view is fullscreen the docked
  panels and the C# windows are not drawn. `hub` shows the start page while no project is open.
- The viewports, Hierarchy, Inspector, Content, Console and Layouts derive from `panel_base`:
  `render_panel` opens the window with `get_window_flags()` and calls `draw_ui`;
  `set_visible_force` / `hold_visible_force` keep a hidden view rendering for captures. The
  other windows are plain classes that `panel.cpp` draws, most of them with their view name.
- What the Scene view was left as (camera, transform tool, snapping: `editing/view_setup.h`) is
  kept in `project_editor_settings::scene_view`: `scene_panel::keep_view_setup` takes it as the
  project closes, `on_project_opened` gives it back. The grid, the icons and the gizmos are written
  there as the user changes them (`carry_change`), so what an MCP tool hides for a capture is not
  kept. The theme is the user's, not the project's:
  `editor_settings::appearance`.
- The Console shows warnings and errors that read the same as one row with a count
  (`console_log_panel`, Group Repeats); the history the MCP log tools read keeps every line.
- The Console, its copied text and the status bar name where a log was made only when a script made it
  (user rule: a line in the engine's own code tells a user nothing). `logs_get_recent` names it for
  every log; `Log.txt` for none. A message says by itself what went wrong and with what.
- The viewports drive scenes: `scene_panel` updates its own scene (editor camera and
  editor-only entities) and the prefab scene while visible; `game_panel` updates the game
  scene every frame and renders it while visible or forced.
- The Scene view can be culled for another camera (`view_culling`, the toolbar's Cull With). What asks for a model's level
  of detail for the Scene view takes `scene_panel::get_culling_camera()`, never the view's own camera.
- Picking (`picking_manager`): a click takes the entity seen most around the cursor (models,
  Lines and Trails, text and UI bounds, the icons of `billboard_components`). The first click on
  a nested entity selects its logical top-level entity, the next the entity itself
  (`get_logical_top_level_entity`). A plain click on a model under a decal takes the decal, on a
  selected decal the surface (`pick_decal_over`). Area picks and picks with a callback (drag and
  drop) keep what they hit.
- `editing_manager::do_action` runs an action now, `queue_action` at `execute_actions` during the
  frame update. The selection holds entities and assets as `entt::meta_any` objects.
- `inspector_registry` maps each type registered with `REFLECT_INSPECTOR` /
  `REFLECT_INSPECTOR_INLINE` to its inspector; a type without one is drawn property by property
  (`inspect_var_properties`). Gizmos use the same pattern (`GIZMO_REFLECT`).
- Shared pieces: `panel_section` (folding section header), `panel_hint` (what a panel or list
  says while it is empty: a title, and how to fill it), `settings_view` (the body of a
  settings window), `visualization_modes` (the debug views; free of ImGui, because MCP includes
  it). Widget helpers (`ImGui::AlignedItem`, `ImGui::SetItemTooltipEx`, `ItemBrowser`) are in
  `deps/3rdparty/imgui/imgui_widgets/`, under the `deps/` rules.

## Procedures

- New inspector, attribute reference, gizmo: [add-inspector.md](add-inspector.md).
- Toolbars, strips, bars and handles over a viewport, a new gizmo flag or icon type:
  [panel-toolbars.md](panel-toolbars.md).
- New panel:
  1. A class in its own folder under `editor/editor/hub/panels/`: a window class drawn with its
     view name, like `mcp_panel`, or a `panel_base` with `draw_ui`, which opens with a menu bar
     unless it overrides `get_window_flags()`.
  2. Its view name in `panels_defs.h`; a member in `imgui_panels`, constructed and drawn in
     `panel.cpp`. `init` and `deinit` run only when `imgui_panels::init` / `deinit` call them.
  3. A default dock spot in `dockspace.cpp` if it opens docked, and a Windows menu entry in
     `header_panel.cpp`.
  4. If agents should reach it, `panel_focus` support (`unravel-editor-mcp`).

## Verify

- Build the `editor` target, in RelWithDebInfo too when a `.cpp` was added.
- In the editor (driven through `unravel-editor-mcp`, captured per attempt):
  - the panel docks, survives a layout save and restore, works in a narrow dock and keeps its
    state through play;
  - every edit undoes and redoes and marks the scene unsaved only when it changed content;
  - selection stays in sync across scene, hierarchy and inspector;
  - no red outline (ImGui error), no ID collisions (hidden ids with `##`), and icons look
    centered in a zoomed capture.
- Window or surface changes: open a project from the start page, with `-p`, with `--window`
  geometry, and run the deployed player.

## Entry points

| File | Why |
|------|-----|
| `editor/editor/hub/panels/panel.cpp` | panel construction, frame dispatch |
| `editor/editor/editing/editing_manager.h` | selection, actions, undo, play transitions |
| `editor/editor/editing/actions/editing_action.h` | action contract |
| `editor/editor/hub/panels/inspector_panel/inspectors/inspector.h` | inspector base, `property_layout` |
| `editor/editor/hub/panels/inspector_panel/inspectors/inspectors.cpp` | property drawing, attributes, registry |
| `editor/editor/hub/panels/inspector_panel/inspectors/inspector_entity.cpp` | component headers, icons, Add Component |
| `editor/editor/imgui/integration/imgui_style.cpp` | themes and theme colors |
| `editor/editor/imgui/integration/imgui.h` | fonts and editor ImGui helpers |
