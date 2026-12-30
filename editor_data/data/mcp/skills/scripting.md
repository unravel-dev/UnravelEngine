---
name: scripting
title: C# scripting workflow
description: The script lifecycle - list types, create from template, edit sources, wait for the build, attach by type name as component Script, and configure public fields with their exact C# types - plus what scripts add to the editor - Inspector attributes (headers, ranges, conditions, help boxes, field menu items), gizmo hooks, OnValidate with its field warnings, [ContextMenu] and [MenuItem] commands that run as one undo step, editor scripts in Editor folders, which the game does not ship, custom editors that draw a script's Inspector block in C#, property drawers that draw one type's or one attribute's rows, and editor windows, panels a script draws with fields the project keeps - and the tools that read and click editors and windows without the panels.
order: 60
---
# C# scripting workflow

Scripts are C# classes attached to entities as ScriptComponent instances.
They run their update logic in play mode only.

This skill covers the tool ordering. For the API itself - which types exist, what
their methods are, the script lifecycle, and the language traps - fetch the
`scripting-api` skill and read the engine sources it points at. Do not write a
script from memory of another engine's API.

## The lifecycle (order matters)

1. scripts_list_types - full type names currently compiled and attachable.
2. Create new scripts with scripts_create_batch (name + optional folder in the
   data folder, default scripts) - generates from the project template and
   recompiles once for the batch.
3. Edit source with scripts_get_source (read first) and
   scripts_set_sources_batch (atomic write; recompile defaults true). Address
   a script by key or by entity_id + type_name. Sources live in the project's
   data folder; engine scripts can be read, not written.
4. WAIT for the build before attaching a NEW type: scripts_get_compile_status
   {"wait":true} returns when the build that picks up your edit has finished
   and the editor has loaded it, with that build's errors (key, line,
   message) - fix those, write again, wait again. Attaching a type name that is
   not compiled yet fails, and play mode will not start while has_errors is
   true.
5. Attach with scene_add_components_batch {"component":"Script","type_name":...}
   and detach with scene_remove_components_batch the same way. The entity
   summary (scene_get_entities_batch detail summary) lists its scripts.
6. Configure public fields with component "Script" and the type_name:
   scene_get/set_component_properties_batch read and write public instance
   fields by name, at their exact C# type (byte, short, long, double ... with
   their ranges), Vector2/3/4, Color, LayerMask, Entity (an entity id, or
   null), assets (Prefab, Texture, Material, Mesh, AnimationClip, Scene,
   PhysicsMaterial, AudioClip, VideoClip, Font, Destructible: a key such as
   app:/data/Prefabs/Enemy.pfb, or null), Gradient (as a color gradient of a component is written), strings
   and enums by value name (a [Flags] enum's flags separated by commas, as
   "Ground, Water" reads). Undo puts the fields back.
7. An entity can carry several scripts of one type. script_index (from 0, as
   the entity summary numbers them) picks one for the property tools and
   scene_remove_components_batch; it defaults to the first.
8. scripts_invoke calls a method on an attached script while playing
   (testing a handler without clicking through the game). In edit mode run
   methods marked as commands with scripts_run_command (below).

## .NET and native libraries

A .dll, .so or .dylib in the project's data folder is a library its scripts can
use. Import one with assets_import_batch (assets_list_types names the type
library).

- A .NET library is there for every script: write `using` for its namespaces.
  A class in it cannot be attached to an entity. Write a script that uses it.
- A native library is called with `[DllImport("solver")]`: the file's name
  without its lib prefix and extension. Add its file for every platform the game
  is built for. A browser game loads no native library.
- A library below a folder named Editor serves editor scripts alone, and the
  game does not ship it.
- A changed native library loads after an editor restart.

## Inspector attributes: how a script's values show

Attributes of `Unravel.Core` on public fields and properties change their rows
in the Inspector. They change nothing the script does at run time.

- `[Header("Movement")]` and `[Space(12)]` put a title and a gap above the
  row. `[Order(-1)]` moves a row: lower first; rows of equal order keep the
  declaration order, fields before properties.
- `[Label("Top Speed")]` names the row, `[Tooltip("...")]` explains it.
- `[Range(0, 10)]`, `[Min(0)]`, `[Max(1)]` and `[Step(0.5f)]` bound and step
  a number.
- `[TextArea(3, 10)]` shows a string as a wrapped box of 3 lines that grows
  to 10.
- `[ColorUsage(false)]` hides a Color's alpha, `[ColorUsage(true, true)]` lets
  its channels go above 1.
- `[ReadOnly]` shows a value that cannot be edited. `[Delayed]` writes a value
  when its edit ends (Enter, or the field losing focus), as one undo step.
- `[ShowIf("mode", Mode.Orbit)]`, `[HideIf("useDefaults")]`,
  `[EnableIf("isCustom")]` and `[DisableIf(...)]` hide the row, or make it
  read only, by another field or property of the same object: a bool (true,
  or one of the values given), an enum (one of the values given; for a
  [Flags] enum, holding all the flags of one of them) or an integer (not 0,
  or one of the values given). A hidden row hides its header, gap and help
  boxes too. No method of the script runs for it beyond a property's getter.
- `[HelpBox("Text.", MessageType.Warning)]` shows a box under the row (None,
  Info, Warning, Error). It always shows: a warning about the value belongs
  in OnValidate's WarnField (below).
- `[ContextMenuItem("Reset Speed", nameof(ResetSpeed))]` adds an item to the
  row's menu (right-click its label). It runs the script's instance method
  without parameters, of any visibility, on each selected entity that carries
  the script, as one undo step; it is a command (below), and
  scripts_list_commands names its field.
- A [Flags] enum's row checks each flag, with Nothing and Everything. A
  Gradient's row is the gradient editor, in an array, a List or a dictionary
  too; it is saved with the scene.
- `[Hide]` removes the row, and the value is not saved. `[Foldable]` folds a
  nested object's section.
- scripts_list_types {"details":true} gives each type's members, what their
  attributes ask for. scene_get_component_properties_batch returns
  inspector {hidden, read_only} for a script: the rows its conditions hide
  and the rows that cannot be edited now.
- A condition naming no member, or a member that is not a bool, an enum or an
  integer, is logged as a warning when the type is first shown; its row shows
  and can be edited.

## Gizmo hooks: the script code edit mode runs

OnDrawGizmos (every active entity) and OnDrawGizmosSelected (the selected
entities) are called by the editor in every frame, in edit mode and in play:
a script draws its ranges, paths and targets there with Gizmos, and they show
while entities are placed. scripts_list_types {"details":true} names the hooks
each type overrides. viewport_get_debug_draw lists what they drew (source
gizmo, with the entity and script), and viewport_set_overlays script_gizmos /
script_gizmos_selected switch them for a capture. Only draw in these hooks:
what they change is not recorded for undo.

## OnValidate: values kept in range, wrong ones flagged

The editor calls OnValidate after a script's values were set: an Inspector
edit with its undo and redo, scene_set_component_properties_batch with its
undo, a paste, a reset, an add of the script, and a scene or prefab opened in
the editor (play end and a recompile open them again). While playing it runs
after the Inspector or a tool edits a running script; scripts the game itself
creates or loads are not validated, and the player never calls it.

- Clamp and derive there: `fireRate = Mathf.Max(0.1f, fireRate);`. A write
  that breaks the rule reads back corrected. Values it derives are no prefab
  overrides and need no undo step of their own: undo puts the edited values
  back and OnValidate derives the rest again. What it changes outside its own
  script is not undone with the edit, so it changes only the script's values.
- `WarnField(nameof(range), "Targets past 40 m are outside the camera's view.")`
  flags a value without changing it. The note shows under that field's row in
  the Inspector, the script's block names the warned fields, and
  scene_get_component_properties_batch returns them as the item's notes
  ([{field, message}]), so read the script back after a write. Each run
  replaces the notes of the run before. A name that is not a public field or
  property of the script is logged as a warning, its note carries
  member false, and the Inspector shows it above the script's fields.
- The run at scene open does not mark the scene unsaved.
- An exception in OnValidate is logged once and clears the notes; what it set
  before the throw stays.
- scripts_list_types {"details":true} lists OnValidate among the hooks a type
  overrides.

## Commands: editor tools written in C#

A task done twice in a scene (snap props to the ground, rename a batch, lay
out a row of prefabs) becomes a command: people run it from the editor's
menus, and agents with scripts_run_command, and each run is one undo step.

- `[ContextMenu("Aim At Nearest Enemy")]` on a public instance method of a
  script component, without parameters: it is listed in the script's settings
  menu in the Inspector (the cog on its header) and runs on each selected
  entity that carries the script. `ShowAsButton = true` also shows it as a
  button at the end of the script's block.
- `[MenuItem("Tools/Turrets/Snap To Terrain")]` on a public static method that
  takes nothing or `Entity[] selection` (the selected entities): the first
  path segment names a menu of the menu bar (an existing one gets the item at
  its end, a new name adds a menu), the segments between are submenus, and
  `Priority` orders the items of a menu.
- `[ContextMenuItem]` items of a script's fields are commands too (above):
  their id is "Type.Method", or "Type.field.Method" when another command has
  that id.
- scripts_list_commands lists the commands with their summaries (the methods'
  XML docs) and the entities that carry each context menu's script; warnings
  names methods marked as commands whose shape is wrong (parameters, async,
  returning a task or coroutine). scripts_list_types {"details":true} names
  each type's commands.
- scripts_run_command {"command":"Turret.AimAtNearestEnemy","entity_ids":[...]}
  runs one (left out, entity_ids is the selection). In edit mode what it
  changed in the scene is one undo step named after its label (edit_undo
  takes it back); a command that changes nothing makes no step and leaves the
  scene saved. In play it changes the running game, which play stopping puts
  back. The result holds each call's return value, the counts of entities
  created, destroyed and changed, and on an exception the error with the
  script file and line; what ran before it stays changed.
- What a command reaches in edit mode: the scene (find entities, instantiate
  prefabs, add and remove components, set values, destroy) and
  `TerrainComponent.SampleHeight` for the ground under a point. Physics
  queries hit nothing outside play, and no script update runs, so coroutines
  and awaits never continue: a command does all its work before it returns.
- What the undo step cannot see: a change made through a script object kept
  from an earlier call (a static list filled by a previous command) and files
  a command writes. Find what a command changes in the same call.
- scripts_invoke stays a play-mode tool: edit-mode code runs only through
  methods marked as commands.

## Editor scripts: tools the game does not ship

- Every .cs file under a folder named `Editor`, at any depth of the data
  folder (scripts/Editor/LevelTools.cs), is an editor script. Editor scripts
  build into a library of their own, which the editor loads and a deploy
  never ships: a tool only the editor needs (a [MenuItem] command) goes there.
- Editor scripts may use the game's types; the game's scripts cannot use
  theirs. A game script that names an editor script's type does not build,
  and the build's errors end with a line that says so: move the type the game
  needs out of the Editor folder, or the code that uses it into one.
- A script component in an Editor folder cannot be attached: the editor logs
  a warning that names it, and scripts_list_types does not list it.
- scripts_set_sources_batch builds the library each written file belongs to.
  An edit of editor scripts alone keeps the scenes and the undo history; an
  edit of the game's scripts builds the editor scripts again after them.
  scripts_get_compile_status waits for both builds and lists the errors of
  both, and play does not start while either has errors.

## Custom editors: a script's Inspector block drawn in C#

- An editor script class derived from `Editor` (namespace
  `Unravel.EditorTools`) and marked `[CustomEditor(typeof(Turret))]` draws the
  Inspector block of that script type in place of its default rows;
  `[CustomEditor(typeof(Turret), true)]` draws derived types too. `OnEnable`
  finds the values (`range = serializedObject.FindProperty("range")`), and
  `OnInspectorGUI` draws each frame with `EditorGUILayout`: `PropertyField` for
  a member's default row, widgets such as `Slider`, `Toggle` and `HelpBox`,
  `Button`, `CommandButton("Method")` for a `[ContextMenu]` command, and the
  `HorizontalScope` / `EditorGUI.DisabledScope` scopes. `PropertyField` draws
  a value's property drawer when it has one.
- Values are written through the properties
  (`range.floatValue = EditorGUILayout.Slider(...)`): each member's write is
  one undo step (a drag is one), records the prefab override and runs
  OnValidate. What a `Button`'s branch changes, `target` included, is one undo
  step named after the button. `boxedValue` of a list or an object is a copy:
  change it and assign it back.
- With several entities selected the values shown are the last selected
  entity's, and a write reaches the script on every selected entity.
- A custom editor changes only how the Inspector draws the script:
  scene_get_component_properties_batch and scene_set_component_properties_batch
  read and write the same values with or without it.
- An editor that throws is replaced by the default rows under a note naming
  the exception, logged once (logs_get_recent); it draws again after a value
  changes or the scripts reload. An editor class the Inspector cannot use (no
  `[CustomEditor]`, no constructor without parameters, a type that is not a
  script component) is named in a warning in the log.

## Property drawers: one type's or one attribute's rows

- An editor script class derived from `PropertyDrawer` and marked
  `[CustomPropertyDrawer(typeof(FloatRange))]` draws every value of that type
  (members, nested members, list and array elements);
  `[CustomPropertyDrawer(typeof(PercentAttribute))]` draws every member that
  carries that attribute, element by element for a list. The attribute class
  derives from `PropertyAttribute` and stays in the game's scripts. An
  attribute's drawer comes before a type's.
- `OnGUI(SerializedProperty property, string label)` draws with
  `EditorGUILayout` and writes through `property`, one undo step per call
  that records the prefab override and runs OnValidate. `attribute` is the
  attribute that chose it; an element's label is empty, its row shows
  "Element N". `PropertyField(property)` inside it draws the default row.
- A drawer changes only how the Inspector draws the value: the component
  read and write tools are the same with or without it.
- A drawer that throws gives way to the default row under a note naming the
  exception, logged once, until the scripts reload. A drawer class the
  Inspector cannot use is named in a warning in the log.
- On a prefab instance, a drawer's write of a value inside a member marks
  the whole member overridden.

## Editor windows: panels an editor script draws

- An editor script class derived from `EditorWindow` (namespace
  `Unravel.EditorTools`) is a panel of the editor that docks and tabs as the
  editor's own do. A static `[MenuItem("Windows/...")]` method opens it with
  `GetWindow<T>("Title")`, which also brings an open one to the front: the
  editor keeps one window of each type. Run that command with
  scripts_run_command to open it.
- `OnGUI` draws it with `EditorGUILayout` on every editor frame it is
  visible, in edit mode and in play. `DrawFields()` draws its own public
  fields as the Inspector draws a script's; those edits make no undo step.
  `Selection.activeEntity` and `Selection.entities` are the selected entities
  of the edited scene, or of the running game in play. A `Button`'s branch
  that changes the scene is one undo step named after the button, in edit
  mode. `PropertyField`, `DrawDefaultInspector` and `CommandButton` throw in a
  window: it inspects no script.
- Its public fields and properties are kept per project, through play,
  reloads, editor restarts and while it is closed; an `Entity` field is empty
  after each reload. `OnEnable` runs after they load, `OnDisable` before they
  are kept, and a window open when the project closed opens again with it.
- An `OnGUI` that throws shows a note in the window and is logged once; an
  `OnEnable` that throws keeps it closed and is logged; a window whose type is
  gone closes with a warning that names it.

## Reading and clicking editors and windows

The tools run a custom editor or a window's `OnGUI` once with nothing drawn
and list what it would show: the Inspector need not show the entity, and the
window need not be open.

- inspector_get_layout {"entity_id":..., "type_name":"Turret"} lists a
  script's Inspector block in order. Widgets: row (a member's or a list
  element's row: path, value when the component tools read the member, min
  and max, drawer when a property drawer draws it, hidden or read_only when
  its attributes say so now), value, popup, flags, range, label, help,
  foldout, button, command and progress; disabled marks what takes no click
  now. A script without a custom editor lists its rows and the commands it
  shows as buttons. open_foldouts lists what the editor's closed foldouts
  hold.
- inspector_press_button {"entity_id":..., "type_name":"Turret",
  "press":"Reset"} clicks one button. press is the press name the layout
  gives: the label, then "Reset#2" for a second button labelled the same. A
  button's click is one undo step named after it, as a click in the
  Inspector is; a command runs as scripts_run_command runs it.
- window_list lists the window types with their titles, whether they are
  open, and the [MenuItem] paths their classes declare. window_open and
  window_close open and close one. window_get_layout {"type_name":"LevelTools"}
  lists a window's widgets as inspector_get_layout does, with its fields and
  their values. window_set_fields {"type_name":"LevelTools","values":{...}}
  writes its fields, all or none, with no undo step. window_press_button
  clicks one of its buttons. A closed window is read and clicked in a window
  made for the call from its kept fields: its OnEnable runs before and its
  OnDisable after, and a click keeps the fields it leaves.
- scripts_list_types {"details":true} names a type's custom editor (editor)
  and the drawers of its members (drawers).
- Write editors and windows that agents can drive: put each action in a
  [ContextMenu] or [MenuItem] method (CommandButton draws one in an editor),
  which menus and scripts_run_command run by name; flag wrong values with
  WarnField in OnValidate, which the component read returns; keep what a tool
  edits in public fields, which the component and window tools write.
- editor:/data/scripts/samples/ holds one of each, for the engine samples:
  SampleOrbitComponentEditor draws SampleOrbitComponent's block,
  SampleAngleDrawer draws members marked [SampleAngle]
  (SampleHorde.meshYawOffset), and SampleHordeMonitor is a window
  (Windows/Samples/Horde Monitor) that watches the selected horde.
  scripts_get_source {"key":"editor:/data/scripts/samples/SampleHordeMonitor.cs"}
  reads one. To start a tool from one, copy it into an Editor folder of the
  project and rename the class, its [MenuItem] path and the type it draws:
  an unchanged copy is a second editor of the same type and a second menu
  item at the same path.
- A property drawer draws inside its row, so its buttons are not in a layout
  and take no press: give an action an agent needs a command instead.

## Do

- Fetch `scripting-api` first, and copy from `engine:/data/scripts/samples/`
  rather than starting a gameplay script from scratch.
- Read existing source before editing it; write whole files, not diffs.
- Recompile once per batch of source edits (the default), not per file.
- Test behavior in play mode (verification skill); script update logic does
  not run in edit mode.
- Start a play test of a game that keeps Preferences or Saves from a first run
  with game_data_delete {"preferences":true,"saves":true} in edit mode, as
  Edit > Game Data does. The folder they live in is editor_get_status
  project.game_data; the game deployed for this computer uses it too.
- In async script code, pass destroyCancellationToken to every awaited call
  (Awaitable waits, Task.Delay, Task.Run). When the script is destroyed or play
  stops, its pending awaits end cancelled and their catch and finally blocks
  run; a task that finishes later is dropped with the code awaiting it. Await
  task.WaitAsync(destroyCancellationToken) when cleanup must run with the script.

## Do not

- Do not guess type names - take them from scripts_list_types (the short name
  works when it is unique).
- Do not edit .cs files on disk directly; scripts_set_sources_batch writes
  atomically and triggers the recompile the editor expects.
- Do not rename a script file on disk: assets_move_batch renames the file and
  its class together.
- Do not block on async code in a script with .Result, .Wait() or
  GetAwaiter().GetResult(): awaited code resumes on the script thread, which is
  the one waiting, so play freezes. Await it instead. The log reports such a
  wait after 3 seconds.
