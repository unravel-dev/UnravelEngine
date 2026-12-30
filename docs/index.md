---
_layout: landing
title: Scripting API
description: Guides and C# reference for scripting games and editor tools with Unravel Engine.
---

<div class="home-hero">
<div>

# Script your game in C#

Guides and the full reference for game scripts and editor tools in Unravel Engine. Save a script and
the editor compiles it, then press F5 to play.

<div class="home-actions">

[Get started](markdown/getting-started.md)
[Browse the API](xref:Unravel.Core)
[Download the editor](https://github.com/unravel-dev/UnravelEngine/releases)

</div>
</div>
<div>

![The Unravel editor with a lit scene, its hierarchy, its assets and the settings of a volume](images/editor.webp)

</div>
</div>

<div class="home-section">

## A script is a component

Write a class, add it to an entity, and the engine calls the methods it overrides. This one is a whole
pickup.

<div class="home-example">
<div>

```csharp
using Unravel.Core;

public class Coin : ScriptComponent
{
    [Tooltip("Degrees the coin turns in a second.")]
    public float turnSpeed = 90.0f;

    [Tooltip("The sound of picking it up.")]
    public AudioClip pickupSound;

    public override void OnUpdate()
    {
        transform.RotateAxis(turnSpeed * Time.deltaTime, Vector3.up);
    }

    public override void OnSensorEnter(Collision collision)
    {
        if (collision.entity.tag != "Player")
            return;

        Audio.PlayOneShot(pickupSound, transform.position);
        Scene.DestroyEntity(owner);
    }
}
```

</div>
<div>

### Fields become settings

`turnSpeed` and `pickupSound` show in the Inspector, with their tooltips. Values can change while the
game plays. [Shape the Inspector](markdown/editor-tools-in-csharp.md)

### Override what you need

`OnUpdate` runs in every frame and `OnSensorEnter` when a body enters the coin's sensor.
[See every callback](xref:Unravel.Core.ScriptComponent)

### The engine is one call away

Sound, physics, input, scenes and saves are plain C# calls, with no setup in the script.
[How a game is put together](markdown/introduction.md)

### To try it

Give the coin a Physics component with a shape and turn on **Is Sensor**. The player needs the tag
`Player` and a body that moves, such as a Character Controller.
[Make a first project](markdown/getting-started.md)

</div>
</div>
</div>

<div class="home-section">

## Guides

<div class="home-cards">
<div>

### [Getting Started](markdown/getting-started.md)

From an empty project to a cube you drive, with a camera that follows it.

</div>
<div>

### [Introduction](markdown/introduction.md)

Scenes, entities and scripts, the order the callbacks run in, and what may surprise you.

</div>
<div>

### [Navigation](markdown/navigation.md)

Characters that find their way, from one hero to a horde, with doors, links and moving ground.

</div>
<div>

### [Animation Retargeting](markdown/animation-retargeting.md)

One clip played on characters with other skeletons, and what to check when it looks wrong.

</div>
<div>

### [Editor Tools in C#](markdown/editor-tools-in-csharp.md)

Gizmos, Inspector attributes, commands, custom editors and windows of your own.

</div>
</div>
</div>

<div class="home-section">

## The API by topic

The types to start from. The search box at the top finds the rest.

<div class="home-topics">
<div>

### Scripts and entities

- [ScriptComponent](xref:Unravel.Core.ScriptComponent)
- [Entity](xref:Unravel.Core.Entity)
- [TransformComponent](xref:Unravel.Core.TransformComponent)
- [Prefab](xref:Unravel.Core.Prefab)
- [Coroutine](xref:Unravel.Core.Coroutine)
- [Time](xref:Unravel.Core.Time)

</div>
<div>

### Math

- [Vector3](xref:Global.Vector3)
- [Quaternion](xref:Global.Quaternion)
- [Mathf](xref:Global.Mathf)
- [Color](xref:Global.Color)
- [Random](xref:Global.Random)
- [Curve](xref:Global.Curve)

</div>
<div>

### Input

- [Input](xref:Unravel.Core.Input)
- [KeyCode](xref:Unravel.Core.KeyCode)
- [GamepadButton](xref:Unravel.Core.GamepadButton)
- [Touch](xref:Unravel.Core.Touch)
- [PointerZone](xref:Unravel.Core.PointerZone)
- [Cursor](xref:Unravel.Core.Cursor)

</div>
<div>

### Physics

- [PhysicsComponent](xref:Unravel.Core.PhysicsComponent)
- [Physics](xref:Unravel.Core.Physics)
- [CharacterControllerComponent](xref:Unravel.Core.CharacterControllerComponent)
- [JointComponent](xref:Unravel.Core.JointComponent)
- [RagdollComponent](xref:Unravel.Core.RagdollComponent)
- [DestructibleComponent](xref:Unravel.Core.DestructibleComponent)

</div>
<div>

### Navigation

- [NavAgentComponent](xref:Unravel.Core.NavAgentComponent)
- [Navigation](xref:Unravel.Core.Navigation)
- [NavGroup](xref:Unravel.Core.NavGroup)
- [NavLinkComponent](xref:Unravel.Core.NavLinkComponent)
- [NavObstacleComponent](xref:Unravel.Core.NavObstacleComponent)

</div>
<div>

### Animation

- [AnimationComponent](xref:Unravel.Core.AnimationComponent)
- [AnimationController](xref:Unravel.Core.AnimationController)
- [RootMotion](xref:Unravel.Core.RootMotion)
- [FootIKComponent](xref:Unravel.Core.FootIKComponent)
- [SpringBoneComponent](xref:Unravel.Core.SpringBoneComponent)

</div>
<div>

### Rendering

- [CameraComponent](xref:Unravel.Core.CameraComponent)
- [LightComponent](xref:Unravel.Core.LightComponent)
- [ModelComponent](xref:Unravel.Core.ModelComponent)
- [Material](xref:Unravel.Core.Material)
- [ParticleEmitterComponent](xref:Unravel.Core.ParticleEmitterComponent)
- [VolumeComponent](xref:Unravel.Core.VolumeComponent)

</div>
<div>

### Game UI

- [UIDocumentComponent](xref:Unravel.Core.UIDocumentComponent)
- [UIElement](xref:Unravel.Core.UIElement)
- [UIDataModel](xref:Unravel.Core.UIDataModel)
- [UIAnimation](xref:Unravel.Core.UIAnimation)
- [TextComponent](xref:Unravel.Core.TextComponent)

</div>
<div>

### Audio and video

- [Audio](xref:Unravel.Core.Audio)
- [AudioSourceComponent](xref:Unravel.Core.AudioSourceComponent)
- [AudioBus](xref:Unravel.Core.AudioBus)
- [VideoPlayerComponent](xref:Unravel.Core.VideoPlayerComponent)

</div>
<div>

### Assets, scenes and saves

- [Assets](xref:Unravel.Core.Assets)
- [Scene](xref:Unravel.Core.Scene)
- [SceneLoad](xref:Unravel.Core.SceneLoad)
- [Saves](xref:Unravel.Core.Saves)
- [Preferences](xref:Unravel.Core.Preferences)

</div>
<div>

### Debugging

- [Log](xref:Unravel.Core.Log)
- [Gizmos](xref:Unravel.Core.Gizmos)
- [Profiler](xref:Unravel.Core.Profiler)
- [GCMonitor](xref:Unravel.Core.GCMonitor)

</div>
<div>

### Editor tools

- [EditorWindow](xref:Unravel.EditorTools.EditorWindow)
- [Editor](xref:Unravel.EditorTools.Editor)
- [PropertyDrawer](xref:Unravel.EditorTools.PropertyDrawer)
- [EditorGUILayout](xref:Unravel.EditorTools.EditorGUILayout)
- [Selection](xref:Unravel.EditorTools.Selection)

</div>
</div>
</div>

<div class="home-section">

## Beyond this site

<div class="home-cards">
<div>

### [Sample projects](markdown/getting-started.md#learn-from-the-samples)

Whole games and playgrounds to download from the editor's start page and take apart.

</div>
<div>

### [C++ API](https://unravel-dev.github.io/UnravelEngine/engine-api/html/)

The classes of the engine and the editor, for work on the engine itself.

</div>
<div>

### [Source code](https://github.com/unravel-dev/UnravelEngine)

The engine, the editor and this documentation, with the issues and releases.

</div>
<div>

### [Discord](https://discord.gg/y8KjZ8MMP)

Ask a question or show what you are making.

</div>
</div>
</div>
