# Introduction

Games made with Unravel Engine are scripted in C#. This site has two parts: **Docs**, the guides you
are reading, and **API**, the reference of every type and member a script can use. New to the
engine? Start with [Getting Started](getting-started.md), which goes from an empty project to a cube
you can drive with a camera behind it.

## How a game is put together

- A **project** is a folder. Everything you make lives in its `data` folder, and the Content Browser
  shows it.
- A **scene** is a level: a tree of entities, saved as a `.spfb` file.
- An **entity** is a thing in a scene. It has a name, a transform (position, rotation and scale) and
  the components you give it.
- A **component** gives an entity one ability: Model draws it, Physics makes it a body, Light shines.
- A **script** is a component you write: a C# class derived from
  [ScriptComponent](xref:Unravel.Core.ScriptComponent).
- A **prefab** is an entity saved as a `.pfb` file, with its children and components, to be placed or
  spawned many times.

## How a script runs

The engine calls the methods a script overrides. The common ones, in order:

| Method | When it is called |
|---|---|
| `OnCreate` | Once, when the script is made. |
| `OnEnable` | Each time the script becomes active. |
| `OnStart` | Once, before its first update. |
| `OnFixedUpdate` | In every physics step, at a fixed rate. Apply forces here. |
| `OnUpdate` | In every frame. Read input and move things here. |
| `OnLateUpdate` | In every frame, after every `OnUpdate`. Cameras that follow something move here. |
| `OnDisable` | Each time the script stops being active. |
| `OnDestroy` | Once, when the script or its entity is destroyed. |

They run while the game plays. The editor calls a few more while you work, such as `OnValidate` and
`OnDrawGizmos`: see [Editor Tools in C#](editor-tools-in-csharp.md).

## Things that may surprise you

- **`Entity` is a struct, so it is never `null`.** Ask `entity.IsValid()`, or write `if (entity)`.
- **Input goes by action names.** `Input.IsPressed("Jump")` asks for the Jump action, which the
  project binds to keys and buttons. The [Input](xref:Unravel.Core.Input) class takes key codes too.
- **The math types need no `using`.** `Vector3`, `Quaternion`, `Mathf`, `Color` and `Random` belong to
  no namespace. The API part lists them under **Global**, which is only a heading of this site.
- **`Random` is the engine's.** In a file with `using System;`, write `System.Random` in full for the
  one of .NET.
- **Assets have keys.** `Assets.GetAsset<Material>("app:/data/Materials/Gold.mat")` loads a file of
  the project, and `engine:/` starts the keys of the files that come with the engine.
- **Units are metres, seconds and degrees.** Y is up and Z is forward.

## Where to go next

- [Getting Started](getting-started.md): a first project, step by step.
- [Navigation](navigation.md): characters that find their way, from one hero to a horde.
- [Animation Retargeting](animation-retargeting.md): one clip played on characters with other skeletons.
- [Editor Tools in C#](editor-tools-in-csharp.md): gizmos, Inspector attributes, custom editors and windows.
- The sample projects on the editor's start page, listed at the end of
  [Getting Started](getting-started.md#learn-from-the-samples).
