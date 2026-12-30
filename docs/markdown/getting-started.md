# Getting Started

This page goes from nothing to a small scene that plays: a cube you drive with the keyboard or a
gamepad, and a camera that follows it. It takes two scripts.

## 1. Install

1. Download the editor for Windows or Linux from
   [Releases](https://github.com/unravel-dev/UnravelEngine/releases) and unzip it.
2. Install the [.NET 10 SDK](https://dotnet.microsoft.com/download/dotnet/10.0). Scripts are compiled
   with it, so a .NET runtime alone is not enough.
3. Run `unravel-editor` (`unravel-editor.exe` on Windows).

The [README](https://github.com/unravel-dev/UnravelEngine#getting-started) has the system
requirements and the .NET steps for Linux.

## 2. Create a project

1. On the start page choose **New Project**, give it a name and a location, and press **Create Project**.
2. The project opens and asks for a preset for its first scene. Pick **Standard** and press **Create**.
   The scene gets a Main Camera, a sun with a sky, and the lighting and post-processing of the preset.
3. In the Hierarchy open the **+** menu and pick **3D Objects > Cube**. Add a **Plane** the same way,
   and move it down half a metre so the cube stands on it.
4. Save the scene with **Ctrl+S**.

## 3. Write a script

1. Right-click in the Content Browser and pick **Create > C# Script**. Name it `CubeMover`. The class in
   the file takes the name of the file.
2. Open the file, replace what is in it with this, and save:

```csharp
using Unravel.Core;

/// <summary>Moves its entity over the ground with the Horizontal and Vertical actions.</summary>
public class CubeMover : ScriptComponent
{
    [Tooltip("Speed in metres per second.")]
    [Range(1, 20)]
    public float speed = 5.0f;

    [Tooltip("How many times faster the entity moves while Run is held.")]
    public float runFactor = 2.0f;

    public override void OnUpdate()
    {
        var direction = new Vector3(Input.GetAnalogValue("Horizontal"), 0.0f, Input.GetAnalogValue("Vertical"));

        // Two keys at once would make the diagonal faster than a straight line.
        if (direction.magnitude > 1.0f)
            direction = direction.normalized;

        float currentSpeed = Input.IsDown("Run") ? speed * runFactor : speed;
        transform.position += direction * currentSpeed * Time.deltaTime;
    }
}
```

The editor compiles scripts when you save them. A mistake shows in the Console with its file and line,
and the game cannot be played until it is fixed.

## 4. Play

1. Select the cube. In the Inspector press **Add Component** and pick **Scripting > CubeMover**, or drag
   the script file onto the Inspector.
2. Press **F5**, or the Run button at the top of the window.
3. Drive the cube with WASD, the arrow keys or the left stick. Hold left Shift to run.
4. Change **Speed** in the Inspector while the game plays. The cube follows at once.
5. Press **F5** again to stop. The scene goes back to how it was before you played, the speed included.

`Horizontal`, `Vertical` and `Run` are actions every new project has. Others are `Jump` (Space), `Submit`
(Enter), `Cancel` (Escape), `Mouse X` and `Mouse Y`. Add your own, or change the keys, in
**Edit > Project Settings...**, on the Input page.

## 5. Follow the cube

A script can hold a reference to another entity. Create a second script, `FollowCamera`:

```csharp
using Unravel.Core;

/// <summary>Keeps its entity at an offset from a target and looks at it.</summary>
public class FollowCamera : ScriptComponent
{
    [Tooltip("The entity to follow.")]
    public Entity target;

    [Tooltip("Where the camera stays, measured from the target, in metres.")]
    public Vector3 offset = new Vector3(0.0f, 4.0f, -8.0f);

    [Tooltip("Seconds the camera takes to catch up.")]
    public float smoothTime = 0.2f;

    private Vector3 velocity;

    public override void OnStart()
    {
        if (!target.IsValid())
            Log.Warning("FollowCamera has no target, so the camera stays where it is.");
    }

    // After every OnUpdate, so the target has already moved in this frame.
    public override void OnLateUpdate()
    {
        if (!target.IsValid())
            return;

        Vector3 targetPosition = target.transform.position;
        transform.position = Vector3.SmoothDamp(
            transform.position, targetPosition + offset, ref velocity, smoothTime, Mathf.Infinity, Time.deltaTime);
        transform.forward = (targetPosition - transform.position).normalized;
    }
}
```

1. Add it to the **Main Camera**.
2. Drag the cube from the Hierarchy onto the script's **Target** field.
3. Play. The camera glides after the cube.

## Learn from the samples

**Samples** on the start page lists whole projects you can download and take apart:

| Sample | What to look at in it |
|---|---|
| 2048 | A small complete game: input with swipes, pooled prefabs, coroutines, a HUD, a saved best score |
| Barrowlight | A large complete game: crowds of enemies, upgrades, menus, audio buses, save slots |
| Physics Playground | Ragdolls, joints, a buggy, water, explosions, walls and glass that break |
| Navigation Playground | Agents, areas, doors, links and a horde |
| Animation Gallery | Blend spaces, layers, root motion, retargeting, IK, morph targets |
| Game UI | Menus and HUDs bound to C#, and UI placed in the world |
| Spell Arena | Particles with sub-emitters and ribbons, and the scripts that cast them |
| Material Gallery | Surfaces, decals and post-process effects made as material graphs |
| Highland Valley | Terrain, painted layers and a large landscape |
| GI Showcase | Global illumination, reflections and a sun that moves through the day |

The engine also ships
[single scripts](https://github.com/unravel-dev/UnravelEngine/tree/main/engine_data/data/scripts/samples)
to copy from: a character controller, a mouse look, an object that orbits another, an on-screen
joystick, saves and loading in the background.

## Where to go next

- [Introduction](introduction.md): how scenes, entities and scripts fit together, and what may surprise you.
- [Editor Tools in C#](editor-tools-in-csharp.md): show a script's range in the scene, check its values,
  add buttons and windows.
- [ScriptComponent](xref:Unravel.Core.ScriptComponent): everything a script can override.
- **Deploy > Deploy Project** builds the game for desktop, Android or the browser.
