# Editor tools in C#

The scripts of a game can also work for the people and agents who build it. A component can draw
what it computes, keep its own values in range, and offer the actions that set it up, all from the
same C# file and without a line of editor code. This page shows the four parts: drawing with
`Gizmos`, the gizmo hooks, `OnValidate` with field warnings, and commands. It is written for
people working in the editor and for agents driving the editor over MCP; the last section maps the
code for engine work.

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
and clear members while the game runs), in `engine:/data/scripts/samples/`.

## Concepts

- **Edit mode.** The editor with the game stopped. No game update runs there: `OnUpdate`,
  coroutines and physics wait for play. The editor calls only the hooks on this page.
- **Gizmo.** A line, wire shape or label drawn over the scene to show what code computes. People
  see it in the views; agents see it in captures and read it as numbers.
- **Hook.** A method of `ScriptComponent` the editor calls: `OnDrawGizmos`,
  `OnDrawGizmosSelected` and `OnValidate`. A deployed game never calls them.
- **Command.** A method marked with `[ContextMenu]` or `[MenuItem]`. The editor shows it in its
  menus, MCP lists and runs it, and in edit mode each run is one undo step.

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

## 3. OnValidate and field warnings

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

## 4. Commands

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

## 5. For agents: the same tools over MCP

| Task | Tool |
|---|---|
| List what the scripts and hooks drew, with the entity and script of each shape | `viewport_get_debug_draw` |
| Switch the Game view's gizmos and the Scripts row for a capture | `viewport_set_overlays` (`game_gizmos`, `script_gizmos`, `script_gizmos_selected`) |
| See which hooks and commands a script type has | `scripts_list_types` with `details` |
| Read a script's values with its warnings (`notes`) | `scene_get_component_properties_batch` |
| List the commands with their descriptions and the entities they run on | `scripts_list_commands` |
| Run a command on chosen entities or the selection | `scripts_run_command` |
| Take back a command's run or a property write | `edit_undo` |

Read a script back after writing its values: the values `OnValidate` corrected and the warnings it
gave are in the read. A paused game keeps its shapes, so pausing and reading the draw list reads
one frame of what the code believed. The editor's own guides, served by the MCP server, hold the
full rules (`scripting`, `scripting-api`, `verification`).

## 6. When something looks wrong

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

## 7. Where it lives (engine work)

| Part | Files |
|---|---|
| C# API | `engine_data/data/scripts/gizmos/Gizmos.cs`, `engine_data/data/scripts/scene/components/ScriptComponent.cs` (hooks, `WarnField`), `engine_data/data/scripts/system/Attributes.cs` (`ContextMenu`, `MenuItem`), `engine_data/data/scripts/system/ScriptCommands.cs` (the command collector) |
| Draw list and pass | `engine/engine/rendering/debug_draw_list.h`, `engine/engine/rendering/debug_draw_renderer.h`, `engine/engine/scripting/ecs/systems/bindings/gizmos_bindings.cpp` |
| Calling the hooks and commands | `engine/engine/scripting/ecs/systems/script_system.h` (`draw_gizmos`, `validate_script`, `validate_marked_scripts`, the command list) |
| Undo for commands | `engine/engine/scripting/scene_change_recorder.h`, `editor/editor/editing/actions/scene_changes_action.h`, `editor/editor/editing/script_commands.h` |
| Editor UI | `editor/editor/hub/panels/scene_panel/gizmos_menu.cpp` (Scripts row), `editor/editor/hub/panels/inspector_panel/inspectors/inspector_script.cpp` (row warnings, buttons), the header panel's menus |
| MCP | `editor/editor/system/mcp/mcp_tools_scripts.cpp`, `editor/editor/system/mcp/mcp_tools_viewport.cpp`, `editor/editor/system/mcp/mcp_tools_scene.cpp` |
