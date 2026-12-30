# Editor scripts: custom editors, drawers, windows, agent layouts

The editor's own C# library, a project's editor scripts, and the hosts that run them. Read this
before changing `editor/editor/scripting/` or `editor_data/data/scripts/`. What each class does is in
the header comments of `editor_script_system.h`, `custom_editors.h` and `editor_windows.h` (all in
`editor/editor/scripting/`); the C# side (`Unravel.EditorTools`) is
`editor_data/data/scripts/inspector/`. Below: what must stay true across them.

## Libraries

- Every `.cs` under a folder named `Editor` in `app:/data` builds into `app-editor-script.dll` against
  the engine, app and editor libraries. A deploy never ships it (`is_shipped_compiled_file`,
  `editor/core/deploy/files.h`).
- The library can have parts, `app-editor.<package>-script.dll`, one for each package with a script library
  of its own (SKILL.md, "Builds and reloads").
- `editor_script_system` loads the editor libraries into domains of their own after the engine and app
  load. A rebuild of one reloads only it: `editing_manager::on_script_recompile` ignores it, so no
  scene reloads and the undo history stays.
- Editors and windows hold script instances and library types. Before any script library unloads,
  `custom_editor_host::clear` and `editor_window_host::drop_windows` drop them all (each gets its
  `OnDisable`, then a window's fields are kept), and `EditorHost` is `[AutoStaticsCleanup]` for what is
  left. The open windows are made again after an editor library loads.
- Every load and unload of a library changes `script_system::get_libraries_version`, for the editor
  libraries through `set_command_library`. A cache over script types is keyed by it.

## Custom editors and drawers

- One managed call per drawn block (`EditorHost.internal_n2m_draw`) runs the editor. Its widgets are
  internal calls on `EditorInternal`, valid only inside that call: a new one starts with
  `require_draw`, or with `require_inspected_draw` when it reads the inspected script, which a window
  does not have. It draws through `custom_editor_sink`, so the Inspector's sink and the agent layout's
  both get it.
- Typed writes and a Button's branch record through `begin_editor_change`, and the record becomes one
  undo step when the call returns (`finish_editor_change`). A drawer's call inside an editor's
  (`editor_draw::parent`) adds to the editor's record.
- The rows a drawer draws are named from the script (`custom_editor_request::path_depth`,
  `prefab_override_path_cut_scope`), never from the value the drawer draws: prefab overrides are keyed
  by those paths.
- `SerializedProperty` hands out and stores deep copies of lists and saved objects
  (`PropertyPath.DeepCopy`): a live reference would let an editor change the script outside the record.
- A custom editor draws its rows one `PropertyField` at a time, each a walk of the script's members.
  The walk takes them from `get_script_member_listing` (`inspector_script.cpp`), never from
  `get_fields` / `get_properties` per draw.

## Windows

- `editor_window_host` keeps one window per type full name in
  `project_editor_settings::script_windows`: title, open state and fields, also while it is closed.
- A window whose type no library holds closes only once the libraries are settled
  (`are_libraries_settled`). Inside a build's own `on_script_recompile` that build still counts as
  running, so the check repeats at frame end (`recheck_windows`).
- A close a window's own `OnDisable` asks for is the drop under way (`window::is_dropping`).
- Window code and menu commands run in `script_commands::get_scene`: the game while playing, else the
  edited scene or the open prefab's.
- `DrawFields` draws the window object through the Inspector under `script_member_owner_scope`: a
  window is neither a script nor `[Serializable]`.

## Agent layouts

- `custom_editor_host::record_layout` and `record_window_layout` run an editor or a window's `OnGUI`
  into `layout_sink`, which lists each widget, draws nothing and returns every value unchanged. A read
  is not editable, so `SerializedProperty` writes are dropped. A press clicks only the button whose
  press name (label, then `#2`, `#3`) it names, through the same record as a click.
- An Inspector layout uses an editor slot of its own (`make_editor_key` with a mark), so the
  Inspector's editor keeps its state.
- A closed window is read in an object made for the call, and `write_fields` writes into such an object
  first, so a refused value leaves the window as it was.

## Verify

- The editor's library holds sample editors, drawers and windows (`editor_data/data/scripts/samples/`),
  whose `[MenuItem]`s are listed with the project's.
- Over MCP (`editor/editor/system/mcp/mcp_tools_script_editors.cpp`): read with `inspector_get_layout`
  and `window_get_layout`, click with `inspector_press_button` and `window_press_button`, and take a
  click back with `edit_undo`.
- Cost: the Inspector's `Inspector/Script Block` CPU scope (`profiler_get_cpu_scopes`) with the entity
  selected and the Inspector tab in front.
