# Editor tools in C#

The scripts of a game can also work for the people and agents who build it. A component can draw
what it computes, lay out its rows in the Inspector, keep its own values in range, and offer the
actions that set it up, all from the same C# file and without a line of editor code. This page shows
the nine parts: drawing with `Gizmos`, the gizmo hooks, attributes that shape the Inspector's rows,
`OnValidate` with field warnings, commands, editor scripts, which keep tools out of the game, custom
editors, which draw a script's whole block in the Inspector, property drawers, which draw one kind
of value wherever it shows, and editor windows, which are panels of their own. It is written for people working in the editor and for agents driving
the editor over MCP; the last section maps the code for engine work.

## Quick start

A turret that shows its range, keeps its fire rate sane, warns about a range its camera cannot
see, and offers two actions:

```csharp
using Unravel.Core;

public class Turret : ScriptComponent
{
    [Range(1, 60)] public float range = 12.0f;
    public float fireRate = 2.0f;

    public override void OnValidate()
    {
        fireRate = Mathf.Max(0.1f, fireRate);
        if (range > 40.0f)
            WarnField(nameof(range), "Targets past 40 m are outside the turret camera's view.");
    }

    public override void OnDrawGizmosSelected()
    {
        Gizmos.DrawWireSphere(transform.position, range, Color.yellow);
    }

    [ContextMenu("Aim At Nearest Enemy")]
    public void AimAtNearestEnemy() { /* ... */ }

    [MenuItem("Tools/Turrets/Snap To Terrain")]
    public static void SnapToTerrain(Entity[] selection) { /* ... */ }
}
```

1. Save the script and let it build. Add it to an entity.
2. Select the entity: the Scene view draws a yellow sphere of the turret's range.
3. Type a fire rate of -5 in the Inspector: it reads 0.1 as soon as the edit lands.
4. Type a range of 50: the row turns amber and its note says why.
5. Open the script's settings menu (the cog on its header in the Inspector) and pick
   **Aim At Nearest Enemy**, or pick **Tools > Turrets > Snap To Terrain** in the menu bar with some
   turrets selected. Each run is one step that Undo takes back.

The engine's own samples show the same parts in context: `SampleOrbitComponent` (a range check, a
warning, a gizmo and a command button) and `SampleHorde` (gizmos in play, and commands that spawn
and clear members while the game runs), in `engine:/data/scripts/samples/`. The editor's samples in
`editor:/data/scripts/samples/` build on them: `SampleOrbitComponentEditor` (a custom editor of
the orbit), `SampleAngleDrawer` (a drawer of the members marked `[SampleAngle]`, as
`SampleHorde.meshYawOffset`) and `SampleHordeMonitor` (a window, **Windows > Samples > Horde
Monitor**, that watches the selected horde). To start a project's own tool from one, copy it into an
Editor folder of the project and rename the class, its menu path and the type it draws: an
unchanged copy is a second editor of the same type and a second menu item at the same path.

## Concepts

- **Edit mode.** The editor with the game stopped. No game update runs there: `OnUpdate`,
  coroutines and physics wait for play. The editor calls only the hooks on this page.
- **Gizmo.** A line, wire shape or label drawn over the scene to show what code computes. People
  see it in the views; agents see it in captures and read it as numbers.
- **Hook.** A method of `ScriptComponent` the editor calls: `OnDrawGizmos`,
  `OnDrawGizmosSelected` and `OnValidate`. A deployed game never calls them.
- **Inspector attribute.** A C# attribute on a public field or property, such as `[Range]` or
  `[ShowIf]`, that changes the member's row in the Inspector. It changes nothing in the game.
- **Command.** A method marked with `[ContextMenu]` or `[MenuItem]`, or named by a field's
  `[ContextMenuItem]`. The editor shows it in its menus, MCP lists and runs it, and in edit mode
  each run is one undo step.
- **Editor script.** A `.cs` file in a folder named `Editor`. It builds into a library of its own,
  which the editor loads and a deployed game never ships.
- **Custom editor.** An editor script class that draws a script type's block in the Inspector in
  place of its default rows.
- **Property drawer.** An editor script class that draws the rows of one type, or of the members
  that carry one attribute, in every script.
- **Editor window.** An editor script class derived from `EditorWindow`: a panel of the editor that
  the script draws, whose fields the project keeps.

## 1. Drawing with Gizmos

`Gizmos` draws lines, rays, arrows, paths, wire boxes, spheres, capsules, circles, axes and text
labels. Every call takes a color, a duration and whether the scene's geometry hides the shape:

```csharp
public override void OnUpdate()
{
    Gizmos.DrawLine(muzzle.position, target.position, Color.red, duration: 0.2f);
    Gizmos.DrawLabel(transform.position + Vector3.up * 2.0f, state.ToString(), Color.white);
}
```

- A shape without a duration stays until the scripts update again, so draw it in every update that
  should show it. A duration counts game seconds: a pause or a slower time scale holds the shape.
  A paused game keeps its last frame's shapes, and every shape goes when play stops.
- `depthTest` (on by default) hides a shape behind the scene's geometry; off draws it on top.
  Labels are always on top, at a size that follows the view's height.
- The Scene view shows the shapes with its gizmos, the Game view while its **Gizmos** toggle is on.
  A deployed game draws none of them, so they never need removing before shipping.
- At most 16384 shapes and 512 labels show at once; past that new ones are dropped with one warning.
- Unity's `Debug.DrawLine` and `Debug.DrawRay` are `Gizmos.DrawLine` and `Gizmos.DrawRay` here.

## 2. Gizmo hooks

`OnDrawGizmos` is called on the scripts of every active entity, `OnDrawGizmosSelected` on the
selected ones only. The editor calls both in every frame, in edit mode and in play, so a range, a
patrol route or a trigger's reach shows while entities are placed.

- Their shapes last one frame, whatever duration they ask for.
- Only draw in them. A value they change is not recorded for undo and does not mark the scene
  unsaved; `OnValidate` and commands are the places that change values.
- The **Scripts** row of the Scene view's **Gizmos** menu switches them: its Icons cell (all
  objects) for `OnDrawGizmos`, its Gizmos cell (selected) for `OnDrawGizmosSelected`.
- A hook that throws is logged once with its file and line, and skipped until the scene is edited,
  play starts or the scripts build again.

## 3. Inspector attributes

Attributes of `Unravel.Core` on a public field or property change its row in the Inspector: its
name, its bounds, the rows around it and when it shows. They change nothing in the game: the
values are saved and read as without them.

```csharp
using System;
using Unravel.Core;

public enum RigMode { Orbit, Follow }

[Flags]
public enum Layers { None = 0, Ground = 1, Water = 2, Air = 4 }

public class CameraRig : ScriptComponent
{
    [Order(-1)]
    public RigMode mode = RigMode.Orbit;

    [Header("Orbit")]
    [ShowIf("mode", RigMode.Orbit)]
    [Label("Radius"), Tooltip("How far the camera circles, in meters."), Range(1, 20)]
    [ContextMenuItem("Reset Radius", nameof(ResetRadius))]
    public float orbitRadius = 6.0f;

    [Space(12), TextArea(2, 6)]
    public string notes = "";

    [ColorUsage(false)]
    public Color tint = Color.white;

    [ReadOnly]
    public int framesFollowed;

    [Delayed]
    public string target = "Player";

    [HelpBox("Each layer adds a test per frame.", MessageType.Info)]
    public Layers layers = Layers.Ground;

    public Gradient fade = new Gradient(new GradientKey(0.0f, Color.white), new GradientKey(1.0f, Color.black));

    private void ResetRadius()
    {
        orbitRadius = 6.0f;
    }
}
```

| Attribute | The row |
|---|---|
| `[Header("Text")]`, `[Space(12)]` | A title, or a gap in points, above the row. |
| `[Order(n)]` | Moves the row: lower first. Rows of equal order keep the declaration order, fields before properties. |
| `[Label("Text")]`, `[Tooltip("Text.")]` | Names the row; explains it on hover. |
| `[Range(min, max)]`, `[Min(v)]`, `[Max(v)]`, `[Step(v)]` | Bounds a number, and sets how far a drag moves it. |
| `[TextArea(min, max)]` | A wrapped text box of `min` lines that grows to `max`. |
| `[ColorUsage(false)]`, `[ColorUsage(true, true)]` | Hides a color's alpha; lets its channels go above 1. |
| `[ReadOnly]` | Shows the value and does not let it be edited. |
| `[Delayed]` | Writes the value when its edit ends (Enter, or the field losing focus), as one undo step. |
| `[ShowIf]`, `[HideIf]`, `[EnableIf]`, `[DisableIf]` | Shows or hides the row, or lets it be edited or not, by another member's value (below). |
| `[HelpBox("Text.", MessageType.Info)]` | A box under the row: `None`, `Info`, `Warning` or `Error`. |
| `[ContextMenuItem("Label", nameof(Method))]` | An item in the row's menu (right-click its label) that runs the method. |
| `[Foldable]` | Lets a nested object's section fold. |
| `[Hide]` | No row, and the value is not saved. |

Conditions name another field or property of the same object, and the values to compare with:

- a bool: true, or one of the values given;
- an enum: one of the values given; for a `[Flags]` enum, holding all the flags of one of them;
- an integer: not 0, or one of the values given.

A hidden row hides its header, gap and help boxes too. Reading the member runs no code of the
script beyond a property's getter. A condition that names no member, or a member that is not a
bool, an enum or an integer, is logged as a warning when the type is first shown; its row then
shows and can be edited.

Two kinds of value get a row of their own:

- A `[Flags]` enum lists its flags with a check box each, under **Nothing** and **Everything**.
- A `Gradient` opens the editor's gradient window and is saved with the scene, as a field, a property
  or an element of an array, a list or a dictionary.

Notes:

- A help box shows whatever the value is. A warning about the value as it is now belongs in
  `OnValidate`'s `WarnField` (section 4).
- A `[ContextMenuItem]` method is an instance method without parameters, of any visibility. It runs
  on each selected entity that carries the script, as one undo step: it is a command (section 5),
  and MCP lists it with the field it belongs to.
- On a list or a dictionary, a member's label and tooltip apply to its row, but its menu items do
  not show.

## 4. OnValidate and field warnings

The editor calls `OnValidate` after it sets a script's values:

- an Inspector edit, with its undo and redo;
- a property write over MCP, with its undo and redo;
- a paste, a reset and an add of the script;
- a scene or prefab opened in the editor, which includes the reload when play stops and after the
  scripts build.

While the game runs it follows the edits the Inspector or a tool makes to a running script. Scripts
the game itself creates or loads are not validated, and a deployed game never calls it.

What to do there:

- **Clamp and derive.** `fireRate = Mathf.Max(0.1f, fireRate);` A value typed or written out of
  range reads back corrected. Values it derives are not prefab overrides and need no undo step of
  their own: undo puts the edited values back and `OnValidate` derives the rest again.
- **Flag, without changing.** `WarnField(nameof(range), "Message.")` gives a field a warning. The
  Inspector colors that field's row, puts the message under its value, and names the warned fields
  at the top of the script's block as links to them. Each run replaces the warnings of the run
  before. Write the message as a sentence that says what goes wrong.
- **Change only this script.** A change to another entity or component is not undone with the
  edit that caused it.

Opening a scene runs `OnValidate` without marking the scene unsaved. An exception in it is logged
once and clears the script's warnings; what it set before the throw stays. A name given to
`WarnField` that is no public field or property of the script is logged, and its warning shows
above the script's fields instead of at a row.

## 5. Commands

A task done twice by hand (snap props to the ground, rename a batch, lay out a row of prefabs)
becomes a command. People run it from the editor's menus, agents run it over MCP, and in edit mode
each run is one undo step that holds everything the command changed in the scene.

- `[ContextMenu("Label")]` marks a public instance method without parameters on a script
  component. It is listed in the script's settings menu in the Inspector and runs on each selected
  entity that carries the script. `ShowAsButton = true` also shows it as a button at the end of the
  script's block.
- `[MenuItem("Menu/Submenu/Label")]` marks a public static method that takes nothing or
  `Entity[] selection`, the selected entities. The first part of the path names a menu of the menu
  bar: a built-in menu gets the item at its end, a new name adds a menu. The parts between are
  submenus, and `Priority` orders the items of a menu.
- The XML doc summary of the method is the command's tooltip in the menus and its description in
  MCP's list.
- A command may return a value; MCP hands it back with the run's result.
- A command that changes nothing makes no undo step and leaves the scene saved.
- In play a command changes the running game, and stopping play puts the scene back.
- A method marked with the wrong shape (parameters, `async`, returning a task or a coroutine) is
  not listed, and a warning names it once.

What a command reaches in edit mode: the scene (find entities, instantiate prefabs, add and remove
components, set values, destroy) and `TerrainComponent.SampleHeight` for the ground under a point.
Physics queries hit nothing outside play, and no script update runs, so coroutines and awaits never
continue: a command does all its work before it returns. The undo step cannot see a change made
through script objects kept from an earlier call (a static list filled by a previous command) or
files a command writes.

## 6. Editor scripts

A tool only the editor needs goes in a folder named `Editor`, at any depth of the project's `data`
folder (`data/scripts/Editor/`, `data/levels/forest/Editor/`). Every `.cs` file under such a folder
is an editor script:

```csharp
// data/scripts/Editor/LevelTools.cs
using Unravel.Core;

public static class LevelTools
{
    /// <summary>Logs how many entities are selected.</summary>
    [MenuItem("Tools/Level/Count Selected")]
    public static void CountSelected(Entity[] selection)
    {
        Log.Info($"{selection.Length} entities are selected.");
    }
}
```

- Editor scripts build into a library of their own, which the editor loads after the game's scripts.
  A deployed game never ships it.
- Editor scripts may use the game's types; the game's scripts cannot use theirs. A game script that
  names an editor script's type does not build, and the build's errors end with a line that says so.
- Their `[MenuItem]` commands are listed and run as any other. A script component in an Editor
  folder cannot be added to an entity: the editor logs a warning that names it.
- An edit of editor scripts alone builds their library alone: the scenes are not reloaded and the
  undo history stays. An edit of the game's scripts builds both, the game's first.
- A build error in an editor script keeps play from starting, as one in a game script does.

## 7. Custom editors

An editor script can draw a script's whole block in the Inspector: a class derived from `Editor`,
marked `[CustomEditor(typeof(T))]`, in an Editor folder. It reads and writes the script's saved
values through `serializedObject`, so its edits undo, mark prefab overrides and run `OnValidate` as
the Inspector's own rows do:

```csharp
// data/scripts/Editor/TurretEditor.cs
using Unravel.Core;
using Unravel.EditorTools;

[CustomEditor(typeof(Turret))]
public class TurretEditor : Editor
{
    private SerializedProperty range;
    private SerializedProperty fireRate;

    public override void OnEnable()
    {
        range = serializedObject.FindProperty("range");
        fireRate = serializedObject.FindProperty("fireRate");
    }

    public override void OnInspectorGUI()
    {
        EditorGUILayout.PropertyField(range);
        fireRate.floatValue = EditorGUILayout.Slider("Shots Per Second", fireRate.floatValue, 0.1f, 10.0f);
        using (new EditorGUILayout.HorizontalScope())
        {
            if (EditorGUILayout.Button("Double Range"))
                range.floatValue *= 2.0f;
            EditorGUILayout.CommandButton(nameof(Turret.AimAtNearestEnemy));
        }
        DrawPropertiesExcluding(serializedObject, "range", "fireRate");
    }
}
```

- `OnEnable` runs when the Inspector starts showing the script (a new selection, a recompile) and
  `OnDisable` when it stops. `OnInspectorGUI` runs on each frame the block is drawn and draws with
  `EditorGUILayout` alone.
- `serializedObject.FindProperty("waves[2].delay")` finds a saved value by its path: member names
  joined by dots, list elements by index. Its typed values (`floatValue`, `intValue`, `boolValue`,
  `stringValue`, `vector3Value`, `colorValue`, `entityValue`, `assetValue`, `enumValueIndex`,
  `boxedValue`, `arraySize` and the others) read the value with the writes made so far;
  `isPrefabOverride`, `hasMultipleDifferentValues` and `editable` describe it.
- A write waits until `OnInspectorGUI` returns, `ApplyModifiedProperties` is called or a default row
  is drawn. It then lands as one undo step named after the member, records the prefab override and
  runs `OnValidate`; the steps of one drag merge into one. A write of the value the script already
  holds is skipped.
- `boxedValue` of a list or a nested object is a copy: change it and assign it back.
- `EditorGUILayout.PropertyField(property)` draws the member's row (label, tooltip, range, warning,
  override mark), with its drawer when it has one, and `DrawDefaultInspector()` or
  `DrawPropertiesExcluding(...)` the rest.
- `EditorGUILayout.Button("Double Range")` is true on the frame it is clicked. What the code changes
  until `OnInspectorGUI` returns, through properties or on `target` directly, is one undo step named
  after the button. `CommandButton("Method")` draws the button of a `[ContextMenu]` command.
- Widgets: `IntField`, `LongField`, `FloatField`, `DoubleField`, `Slider`, `IntSlider`,
  `MinMaxSlider`, `TextField`, `TextArea`, `Toggle`, `Vector2Field`, `Vector3Field`, `Vector4Field`,
  `ColorField`, `Popup`, `EnumPopup`, `EnumFlagsField`, `LayerField`, `ObjectField<T>` (assets),
  `EntityField`, `LabelField`, `HelpBox`, `Foldout`, `Space`, `Separator` and `ProgressBar`. Layout:
  `EditorGUILayout.HorizontalScope` and `VerticalScope`, `EditorGUI.DisabledScope` and
  `EditorGUI.IndentLevelScope`, each opened with `using`. `EditorGUI.BeginChangeCheck` and
  `EndChangeCheck` tell whether the widgets between them changed a value.
- With several entities selected, `targets` holds each one's script. The values shown are `target`'s,
  the script of the entity selected last, and a write through a property reaches all of them;
  `hasMultipleDifferentValues` tells that they differ. Writing the value that is shown changes nothing.
  A written vector or color is written whole; `PropertyField` changes only the part that was edited,
  except in a list's element, whose value it writes whole.
  What a `Button`'s branch changes on `target` directly stays on that script: loop over `targets` to
  change each. A `CommandButton` runs its command on each selected entity. In play, the editor's changes
  go to the running game and make no undo step.
- `[CustomEditor(typeof(Turret), true)]` also draws the scripts derived from `Turret`.
- An editor that throws is replaced by the default rows under a note that names the exception, which
  the log shows once. The editor draws again after a value changes or the scripts reload.

## 8. Property drawers

A drawer draws one kind of value wherever the Inspector shows it: every value of a type, or every
member that carries an attribute. It is an editor script class derived from `PropertyDrawer` and
marked `[CustomPropertyDrawer(typeof(T))]`:

```csharp
// data/scripts/FloatRange.cs (game scripts)
using System;
using Unravel.Core;

[Serializable]
public class FloatRange
{
    public float min = 1.0f;
    public float max = 5.0f;
}

public class PercentAttribute : PropertyAttribute
{
}
```

```csharp
// data/scripts/Editor/Drawers.cs
using Unravel.Core;
using Unravel.EditorTools;

[CustomPropertyDrawer(typeof(FloatRange))]
public class FloatRangeDrawer : PropertyDrawer
{
    public override void OnGUI(SerializedProperty property, string label)
    {
        var min = property.FindPropertyRelative("min");
        var max = property.FindPropertyRelative("max");
        float low = min.floatValue;
        float high = max.floatValue;
        if (EditorGUILayout.MinMaxSlider(label, ref low, ref high, 0.0f, 10.0f))
        {
            min.floatValue = low;
            max.floatValue = high;
        }
    }
}

[CustomPropertyDrawer(typeof(PercentAttribute))]
public class PercentDrawer : PropertyDrawer
{
    public override void OnGUI(SerializedProperty property, string label)
    {
        using (new EditorGUILayout.HorizontalScope())
        {
            property.floatValue = EditorGUILayout.Slider(label, property.floatValue, 0.0f, 1.0f);
            EditorGUILayout.LabelField($"{property.floatValue * 100.0f:0} %");
        }
    }
}
```

With these, every `FloatRange` in the project's scripts is a range slider, and every member marked
`[Percent]` is a slider with its percentage beside it.

- A type's drawer draws each value of that type: a member of a script, a member of a nested object
  and each element of a list or an array. An attribute's drawer draws the member that carries it, and
  each element when the member is a list or an array. The attribute derives from `PropertyAttribute`
  and stays with the game's scripts, which use it.
- An attribute's drawer comes before a type's. `[CustomPropertyDrawer(typeof(T), true)]` also draws
  the types derived from `T`, and the project's drawers come before the editor's own.
- `OnGUI` draws with `EditorGUILayout`, as a custom editor does, and writes through `property`. The
  writes land when `OnGUI` returns, as one undo step that records the prefab override and runs
  `OnValidate`; inside a custom editor they join the editor's step. `attribute` is the attribute that
  chose the drawer (null for a type's drawer) and `fieldInfo` the member's field.
- `label` is the row's label. An element's row already shows its own ("Element 1"), so an element's
  drawer gets an empty label and draws beside it.
- `EditorGUILayout.PropertyField(property)` inside a drawer draws the value's default row, so a drawer
  can add to a row instead of replacing it. In a custom editor, `PropertyField` draws a value's drawer
  when it has one, a list element included.
- A dictionary member is drawn whole: only an attribute's drawer draws it, and its entries keep their
  default rows.
- A drawer that throws gives way to the value's default row under a red note that names the
  exception, which the log shows once. It draws again after the scripts reload.
- On a prefab instance, a drawer's write of a value inside a member (a field of a nested object, an
  element of a list) marks the whole member overridden, as a custom editor's write does; the default
  rows mark the value alone.

## 9. Editor windows

An editor script can open a panel of its own: a class derived from `EditorWindow`, in an Editor
folder. It docks, tabs and undocks as the editor's panels do, and draws with `EditorGUILayout`:

```csharp
// data/scripts/Editor/StackTool.cs
using Unravel.Core;
using Unravel.EditorTools;

public class StackTool : EditorWindow
{
    [Range(0.1f, 10.0f)] public float step = 1.0f;
    public string note = "Raise the selection one step at a time.";

    [MenuItem("Windows/Level/Stack Tool")]
    public static void Open()
    {
        GetWindow<StackTool>("Stack Tool");
    }

    public override void OnGUI()
    {
        DrawFields();
        EditorGUILayout.LabelField("Selected", Selection.entities.Length.ToString());
        if (EditorGUILayout.Button("Raise Selected"))
        {
            foreach (var entity in Selection.entities)
            {
                var position = entity.transform.position;
                position.y += step;
                entity.transform.position = position;
            }
        }
    }
}
```

Pick **Windows > Level > Stack Tool** in the menu bar: the window opens as a tab beside the
Inspector, and docks, tabs and floats wherever the editor's panels do. **Reset** in the Layouts
panel, or a saved layout that does not hold the window, puts it back beside the Inspector.

- `GetWindow<T>(title)` opens the window, or brings it to the front: the editor keeps one window of
  each type. `Close()` closes it, `Focus()` brings it forward, `title` is its tab's title and
  `hasFocus` says whether it had the keyboard focus when it was last drawn.
- The window's public fields and properties, by the rules that save a script's, are kept per
  project: through play, script reloads and editor restarts, and while it is closed. A project that
  had the window open opens it again where it was docked. Its other members start over at each
  reload, and an `Entity` field is empty after one.
- `OnEnable` runs when the window is made (it opens, the project opens with it open, the scripts
  reload), after its kept fields load. `OnDisable` runs when it is dropped (it closes, the scripts
  reload, the project closes), before its fields are kept. `OnGUI` runs on every editor frame the
  window is visible, in edit mode and in play; a window in a hidden tab is not drawn. While the
  editor scripts load, an open window keeps its tab and shows a note in place of its `OnGUI`.
- `DrawFields()` draws the window's own fields as the Inspector draws a script's, with their
  attributes; names passed to it leave those members out. An edit changes the field at once and makes
  no undo step: the fields are the window's settings, not part of the scene.
- `Selection.activeEntity` and `Selection.entities` are the selected entities of the scene the window
  works on: the scene being edited (the open prefab's in prefab mode), or the running game in play.
- In edit mode a `Button` click records the scene changes made until `OnGUI` returns as one undo step
  named after the button. In play, changes go to the running game and play end puts them back.
- `PropertyField`, `DrawDefaultInspector` and `CommandButton` read an inspected script, and a window
  inspects none: they throw `InvalidOperationException` there.
- A window whose `OnGUI` throws shows a red note that names the exception, with a **Retry** button, in
  place of its contents, and the log names it once. A window whose `OnEnable` throws stays closed, and
  `GetWindow` throws `InvalidOperationException`.
- A window whose type is gone, renamed or deleted, closes with a warning in the log. Its values are
  kept for when the type returns.

## 10. For agents: the same tools over MCP

| Task | Tool |
|---|---|
| List what the scripts and hooks drew, with the entity and script of each shape | `viewport_get_debug_draw` |
| Switch the Game view's gizmos and the Scripts row for a capture | `viewport_set_overlays` (`game_gizmos`, `script_gizmos`, `script_gizmos_selected`) |
| See which hooks and commands a script type has, and how its members' rows are shown (`members`: order, label, bounds, conditions) | `scripts_list_types` with `details` |
| See which custom editor draws a script type (`editor`) and which drawers draw its members (`drawers`) | `scripts_list_types` with `details` |
| Read a script's values with its warnings (`notes`) and which rows are hidden or read only now (`inspector`); custom editors and drawers change nothing here | `scene_get_component_properties_batch` |
| Read what a script's Inspector block shows, in order, without the Inspector | `inspector_get_layout` |
| Click a button of a script's block: a custom editor's, or a command it shows | `inspector_press_button` |
| List the editor windows, open or closed, with their menu items | `window_list` |
| Open or close a window | `window_open`, `window_close` |
| Read what a window shows, with its fields | `window_get_layout` |
| Write a window's fields, all or none | `window_set_fields` |
| Click a window's button | `window_press_button` |
| Write a script's values, a `[Flags]` enum and a `Gradient` included | `scene_set_component_properties_batch` |
| List the commands with their descriptions and the entities they run on | `scripts_list_commands` |
| Run a command on chosen entities or the selection | `scripts_run_command` |
| Take back a command's run or a property write | `edit_undo` |

Read a script back after writing its values: the values `OnValidate` corrected and the warnings it
gave are in the read. A `[Flags]` enum reads and writes as the names of its flags separated by
commas (`"Ground, Water"`), or as a number when no name covers it; a `Gradient` takes the form of a
component's color gradient. A `[ContextMenuItem]` command is listed with the field it belongs to.
`scripts_set_sources_batch` builds the library each written file belongs to, and
`scripts_get_compile_status` waits for the editor scripts' build too and lists its errors with the
game's. A paused game keeps its shapes, so pausing and reading the draw list reads
one frame of what the code believed.

The layout tools run a custom editor, or a window's `OnGUI`, once with nothing drawn and list what
it would show: rows (a member's or a list element's, with its value, bounds, drawer and whether it
is hidden or read only), the values a widget shows, labels, help boxes, foldouts and buttons. A read
changes nothing. A press runs the code again with one button clicked, which a layout names by its
label, then `#2`, `#3` for later buttons labelled the same. A button's click is one undo step named
after it, as a click in the panel is, and a command runs as `scripts_run_command` runs it. A window
need not be open: a closed one is read and clicked in a window made for the call from its kept
fields, whose `OnEnable` runs before and `OnDisable` after. So an agent can drive a tool written for
people, and a tool works best for both when its actions are commands, its warnings are field
warnings and its settings are public fields. The editor's own guides, served by the MCP server, hold
the full rules (`scripting`, `scripting-api`, `verification`).

## 11. When something looks wrong

- **Nothing is drawn.** Check the Game view's **Gizmos** toggle, or the Scene view's **Gizmos**
  menu (its master switch and the Scripts row). Code in `OnUpdate` draws only in play; edit mode
  needs a gizmo hook. A deployed game draws nothing.
- **A shape blinks or vanishes.** A shape without a duration lasts until the next update: draw it
  in every update, or give it a duration.
- **A command is missing from the menus.** The script must build without errors; the method must be
  public and match its attribute's shape (look for the warning that names it). A context menu
  command shows only on a script of the selected entity.
- **A command moved nothing in edit mode.** It probably asked physics: raycasts hit nothing outside
  play. Use `TerrainComponent.SampleHeight` for the ground.
- **Undo did not take a change back.** The change was made in a gizmo hook, through state kept from
  an earlier call, or on a file. Make it inside the command, from what the call finds.
- **A value keeps changing back.** `OnValidate` corrects it: read the script's warnings, or its
  `OnValidate`, for the range it keeps.
- **A row is missing or greyed out.** A `[ShowIf]`, `[HideIf]`, `[EnableIf]` or `[DisableIf]`
  decides it from another member's value; a `[Hide]` member has no row. A condition that names no
  member is logged as a warning when the script is first shown.
- **A game script stopped building after a file moved into an Editor folder.** The game's scripts
  cannot use an editor script's types. Move the type the game needs out of the Editor folder, or the
  code that uses it into one.
- **A script cannot be added to an entity.** Its file is in a folder named `Editor`, so it is an
  editor script: move the file out of that folder.
- **A custom editor is not used.** Its class must be in an Editor folder, derive from `Editor`, have a
  constructor without parameters and name a script component in `[CustomEditor]`; the log names an
  editor that breaks one of these. A red note over the default rows names the exception it threw.
- **A custom editor's change does not undo.** The code changed `target` outside a `Button`'s branch.
  Write the value through `serializedObject` instead, or make the change inside the branch.
- **A drawer is not used.** Its class must be in an Editor folder, derive from `PropertyDrawer`, have
  a constructor without parameters and name a type or a `PropertyAttribute` other than a script
  component in `[CustomPropertyDrawer]`; the log names a drawer that breaks one of these. A red note
  under the row names the exception it threw.
- **An editor window does not open.** Its class must be in an Editor folder, derive from
  `EditorWindow`, not be abstract and have a constructor without parameters. When its `OnEnable`
  throws, the log names the exception and the window stays closed.
- **A window forgets a value after play or a reload.** Only its public fields and properties are
  kept, by the rules that save a script's; its other members start over, and an `Entity` field is
  empty after each reload.

## 12. Where it lives (engine work)

| Part | Files |
|---|---|
| C# API | `engine_data/data/scripts/gizmos/Gizmos.cs`, `engine_data/data/scripts/scene/components/ScriptComponent.cs` (hooks, `WarnField`), `engine_data/data/scripts/system/Attributes.cs` (`ContextMenu`, `MenuItem`), `engine_data/data/scripts/system/ScriptCommands.cs` (the command collector) |
| Inspector attributes | `engine_data/data/scripts/system/Attributes.cs` (the attributes), `engine_data/data/scripts/system/ScriptMembers.cs` (describes a type's members to the editor), `editor/editor/hub/panels/inspector_panel/inspectors/inspector_script_members.h` (the description, conditions, flags text), `inspector_script.cpp` (the rows), `engine/engine/scripting/script_gradient.h` and `engine/engine/meta/ecs/components/script_component.cpp` (`Gradient` across the bridge and in the scene file) |
| Draw list and pass | `engine/engine/rendering/debug_draw_list.h`, `engine/engine/rendering/debug_draw_renderer.h`, `engine/engine/scripting/ecs/systems/bindings/gizmos_bindings.cpp` |
| Calling the hooks and commands | `engine/engine/scripting/ecs/systems/script_system.h` (`draw_gizmos`, `validate_script`, `validate_marked_scripts`, the command list) |
| Undo for commands | `engine/engine/scripting/scene_change_recorder.h`, `editor/editor/editing/actions/scene_changes_action.h`, `editor/editor/editing/script_commands.h` |
| Editor UI | `editor/editor/hub/panels/scene_panel/gizmos_menu.cpp` (Scripts row), `editor/editor/hub/panels/inspector_panel/inspectors/inspector_script.cpp` (row warnings, buttons), the header panel's menus |
| Editor scripts | `editor/editor/scripting/editor_script_system.h` (loads and unloads their libraries), `engine/engine/scripting/ecs/systems/script_system.h` (the library registry: `register_library`, `get_script_library`, `install_library`), `editor/core/asset_compiler/asset_compiler.h` (`register_editor_script_libraries`, `build_script_library`), `editor/core/deploy/files.h` (`is_shipped_compiled_file`) |
| Custom editors and drawers | `editor_data/data/scripts/inspector/` (`Editor`, `PropertyDrawer`, `CustomPropertyDrawerAttribute`, `SerializedObject`, `SerializedProperty`, `EditorGUILayout`, `EditorGUI`, `EditorHost`: the editors and drawers the Inspector made, by script block and value), `editor/editor/scripting/custom_editors.h` (the host, its internal calls, the Inspector's widget sink and the layout sink agents read), `editor/editor/hub/panels/inspector_panel/inspectors/inspector_entity.cpp` (where a script block hands over to its editor), `inspector_script.cpp` (where a member's or an element's row hands over to its drawer) |
| Editor windows | `editor_data/data/scripts/inspector/` (`EditorWindow`, `Selection`, `WindowHost`), `editor/editor/scripting/editor_windows.h` (the window host: it makes, draws, drops and keeps the windows), `editor/editor/project/project_editor_settings.h` (`script_windows`, the windows a project keeps), `editor/editor/scripting/custom_editors.h` (`draw_window`: the draw a window's calls act on) |
| Samples | `engine_data/data/scripts/samples/` (the components, `SampleAngleAttribute`), `editor_data/data/scripts/samples/` (their editor, drawer and window) |
| MCP | `editor/editor/system/mcp/mcp_tools_scripts.cpp`, `editor/editor/system/mcp/mcp_tools_script_editors.cpp` (the layout and window tools), `editor/editor/system/mcp/mcp_tools_viewport.cpp`, `editor/editor/system/mcp/mcp_tools_scene.cpp` |
