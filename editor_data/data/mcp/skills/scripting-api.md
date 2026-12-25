---
name: scripting-api
title: C# API reference - where it lives and how to read it
description: The engine's C# API is searchable (scripts_api_search / scripts_api_get) and shipped as readable source under engine:/data/scripts - how to find a type, the four sample components to copy from, and the language rules (lifecycle, Entity is a struct, asset loading, RCSS) that compile errors would otherwise teach you the slow way. Read before writing any script.
order: 65
include: editor:/data/project/UNRAVEL.template
---
# The C# API is readable source, not a black box

## Search it first

`scripts_api_search` finds types and members of the engine's API and of the project's
own scripts by words in their names and documentation; every word must match.
`scripts_api_get` lists a whole type with every public member's C# signature and
summary. Search before writing a helper - the API may already have it (screen and
camera conversions, entity pooling, audio buses, transform child lookup...).

```
scripts_api_search {"query":"camera screen ray"}
scripts_api_search {"query":"pool"}
scripts_api_get {"type":"CameraComponent"}
```

## Read the source for the details

Every type a script can use ships as C# source under `engine:/data/scripts`, and
`scripts_get_source` reads it by protocol path. Read the real declaration instead of
guessing a signature - this engine is not Unity and the near-miss APIs differ.

```
scripts_get_source {"path":"engine:/data/scripts/input/Input.cs"}
```

## Where things are

| Path under `engine:/data/scripts/` | Holds |
|---|---|
| `input/` | `Input` (action-name based), `KeyCode` |
| `scene/` | `Entity`, `Scene`, `Prefab`, `Components`, `LayerMask`, `EntityPool` |
| `scene/components/` | one file per component wrapper - `TransformComponent`, `CharacterControllerComponent`, `PhysicsComponent`, `CameraComponent`, `LightComponent`, `AnimationComponent`, `AudioSourceComponent`, `VideoPlayerComponent`, `TextComponent`, `UIDocumentComponent`, ... |
| `scene/physics/` | `Physics` (raycasts), `Ray`, `RaycastHit`, `Collision`, `ContactPoint`, `ForceMode`, `RigidbodyType` |
| `math/` | `Vector2/3/4`, `Quaternion`, `Mathf`, `Color`, `Bounds`, `Random`, `Gradient`, `Curve`, `MinMaxCurve` |
| `assets/` | `Assets`, `Asset` |
| `audio/` | `Audio`, `AudioVoice`, `AudioBus`, `AudioFalloff` |
| `ui/` | `UIDocument`, `UIElement`, `UIEventManager`, and the event types |
| `system/` | `Application`, `Screen`, `Attributes`, `Profiler`, `Object`, `Permissions` (ask the player for the camera, the microphone, the location or notifications on Android: `await Permissions.RequestAsync(Permissions.Camera)`), `WebPage` (call the page a browser build runs in and read the messages it posts) |
| `logger/`, `gizmos/`, `kinematics/` | `Logger`, `Gizmos`, `Kinematics` |

## Start from a sample, not a blank file

`engine:/data/scripts/samples/` holds working components. They are the fastest
way to see the idioms in context:

- `SampleCharacterController.cs` - movement driven by `Input` actions through
  `CharacterControllerComponent`
- `SampleMouseLookComponent.cs` - mouse-delta look
- `SampleOrbitComponent.cs` - transform animation over time, with the editor hooks: `OnValidate`
  with a `WarnField`, `OnDrawGizmosSelected` and a `[ContextMenu]` shown as a button
- `SampleHorde.cs` - thousands of enemies as arrays drawn with one instanced call, with gizmos and
  `[ContextMenu]` commands that spawn and clear members in play
- `SampleUIWrapperController.cs` - driving a `UIDocument` from script
- `SampleHudController.cs` - a HUD bound to a data model
- `SampleTouchJoystick.cs` - on-screen stick and buttons that drive the virtual gamepad

Read the one closest to the task before writing anything.

## Timing: coroutines and Invoke

Sequences over time are coroutines, not hand-written timers. `StartCoroutine` takes an
iterator; it can yield `null` (next frame), `new WaitForSeconds(s)` (game time),
`new WaitForSecondsRealtime(s)`, `new WaitForFrames(n)`, `new WaitUntil(() => ...)`,
`new WaitWhile(() => ...)`, another iterator (runs inline) or a `Coroutine` (waits for
it). `Invoke(delay, action)` and `InvokeRepeating(delay, interval, action)` are the
one-line forms. Coroutines run after the scripts' updates, pause with the game and stop
when the component is disabled or destroyed; `StopCoroutine` / `StopAllCoroutines`
end them earlier. `Time.unscaledDeltaTime` and `Time.realtimeSinceStartup` ignore the
time scale.

`OnFixedUpdate` and physics run in fixed steps of `Time.fixedDeltaTime` seconds, at most
`Time.maxFixedSteps` a frame. Both start as the project settings (Physics > Fixed Timestep
and Max Fixed Steps). Scripts can set both while playing, and the values last until play
ends. Use a shorter step for fast bodies, or to keep motion smooth at a low
`Time.timeScale`, and raise `Time.maxFixedSteps` with it: when a frame takes longer than its
steps cover, physics and `OnFixedUpdate` run in slow motion.

```csharp
IEnumerator Spin()
{
    yield return new WaitForSeconds(0.5f);
    yield return StartCoroutine(StopReels());   // wait for another coroutine
    Invoke(1.0f, ShowWin);
}
```

## Pooling

High-churn objects (coins, bullets, VFX) come from `EntityPool.For(prefab)`, one shared
pool per prefab: `Acquire(position, rotation)`, `Release(entity)`, `Release(entity, delay)`
(game time; a later Release replaces it). A script on the instance's root that implements
`IPoolable` gets `OnAcquire()` after activation and `OnRelease()` before deactivation -
reset state there instead of in `OnStart`, which runs only once per instance.

## Sounds, lights, materials, particles

- Sounds: `Audio.PlayOneShot(clip, volume, pitch, bus, priority)` (or with a world position)
  plays without an entity and returns an `AudioVoice` (`Stop`, `SetVolume`, `SetPitch`,
  `SetDistance`, `SetFalloff`, `FadeTo`). A 3D one-shot fades linearly from 1 m to silence at 20 m;
  `SetDistance(min, max)` widens it, `SetFalloff(AudioFalloff.Logarithmic)` or `SetFalloff(curve)` shapes it
  (`AudioSourceComponent.falloff`, `.falloffCurve`). UI and announcer sounds are 2D (no position). One-shots and
  `AudioSourceComponent`s share one voice cap (`Audio.maxVoices`, set in the project settings): at the cap, higher
  `priority` is kept, then the louder sound at the listener. A one-shot without a place ends
  (`AudioVoice.isPlaying`); a source plays on unheard and comes back.
  `Audio.SetClipLimit(clip, maxVoices, minInterval)` stops coin-spam stacking;
  `Audio.FadeBusVolume(bus, target, seconds)` and `AudioSourceComponent.FadeTo(volume,
  seconds, stopAtEnd)` ramp on unscaled time.
- Lights: `LightComponent.enabled = false` is off (no light, shadows or GI). `useTemperature` with
  `temperature` (Kelvin) colors a light, `shadowStrength` (0..1) lightens its shadows, and
  `maxDrawDistance` with `drawDistanceFade` turns a point or spot light off far from the camera.
- Materials: two terms. A **shared material** (`Material`, the .mat asset,
  `model.GetSharedMaterial(slot)` / `SetSharedMaterial`) changes every renderer that uses it
  (`material.baseColor = c`; in the editor a script's change lasts until play stops). A
  **material instance** (`model.GetMaterialInstance(slot)`) changes one renderer:
  `instance.emissiveIntensity = 3f`, `instance.baseColor = c`, `instance.colorMap = tex`, or by
  property: `SetColor(MaterialProperty.BaseColor, c)`, `SetFloat(MaterialProperty.Roughness, r)`,
  `SetVector(MaterialProperty.Tiling, v)`, `SetTexture(MaterialProperty.ColorMap, tex)` and the
  matching `GetColor` / `GetFloat` / `GetVector` / `GetTexture` (also on `Material`; a property of
  another type throws `ArgumentException`); values it
  does not override follow the shared material; `instance.Revert(MaterialProperty.X)`,
  `instance.RevertAll()`, `instance.IsOverridden(...)`. Colors and numbers are per instance (the
  renderer keeps sharing the material's instanced draw, `instance.sharesDraw`); textures, tiling
  and modes give it a draw of its own. A material graph's values go by name, on the instance or
  the `Material`: `SetFloat("roughness", 0.3f)`, `SetVector("offset", v4)`, `SetColor("tint", c)`,
  `SetTexture("albedo", tex)` (texture node id), the matching getters, `HasParameter(name)`, and on
  the instance `IsOverridden(name)` / `Revert(name)`; a name the graph lacks throws
  `ArgumentException`. Edits of a shared `Material` are put back when play stops.
- Particles: `emitter.Emit(count)` or `Emit(count, new EmitParams { position = p, velocity = v,
  color = c, size = s, lifetime = t })` bursts regardless of rate or play state.
  Gradients are `Gradient` (color keys), `MinMaxCurve` (random between two), `Curve` and
  `Vector3Curve` (`colorGradient`, `sizeOverLife`, `sizeAxesOverLife`, `speedOverLife`,
  `turbulenceOverLife`, ...). Setting `emissionRate` or `lifetime` keeps the live particles;
  changing `simulationSpace` or `startDelay` clears them, and `maxParticles` rebuilds the emitter. `startSpeed` (`Range<float>`, m/s),
  `drag`, `gravityScale` and `acceleration` (`Vector3`, m/s^2) set the motion;
  `orbitSpeed` (degrees per second) turns the particles about `forceAxis` (`Vector3`, a
  direction in the emitter's space) and `radialSpeed` (m/s) moves them away from it, or onto it
  when negative (`orbitOverLife`, `radialOverLife` multiply them over life);
  `convergeToPoint` brings them to `convergeOffset` in the space of `convergeTarget` (an
  `Entity`; none is the emitter itself) by `convergeOverLife`, and the target may move;
  `startRotation` / `spinSpeed` (`Range<float>`, degrees), `randomSpinDirection`, `sizeAxes`,
  `softFadeDistance`, `frameBlending` and `sortPriority` (lower draws first) are the
  per-emitter look settings; `prewarm` starts a looping emitter full and
  `autoPlay` false keeps one stopped until `Play()`. `Play(true)`, `Stop(true)`, ... drive the
  emitters in the entity's children too. An enum set to a value it does not have is ignored
  with a warning.
- Particle bursts, collisions and events: `bursts = new[] { new ParticleBurst(0f, 40f) }`
  (time, count; or `new ParticleBurst(time, count, cycles, interval)`), `rateOverDistance`,
  `collision = ParticleCollisionMode.Bounce` with `collisionPlanes` (`Vector4` normal + offset),
  and `subEmitters` (`new ParticleSubEmitter(ParticleEventType.Death, target, count)`, then
  `inheritVelocity` / `countMax` as needed) burst another emitter where particles are born, die
  or land. Build bursts and sub-emitters with their constructors: a struct left at its defaults
  has probability 0 and never fires. `collideWith = ParticleCollisionSource.PhysicsColliders`
  (with `collisionLayers`, `collisionQuality`) makes the particles touch the physics world's
  colliders, and `ParticleCollisionSource.SceneSurfaces` whatever opaque surface a camera
  draws, on the GPU: those contacts send no event, leave no decal and fire no sub-emitter, and
  death events give the place a particle would be without them.
  `ParticleCollisionMode.Stick`, `restSpeed`, `alignToSurface`, `lifetimeLoss` and
  `bounceScatter` shape what a contact does, and `collisionDecal` (a `ParticleCollisionDecal`:
  `enabled`, `material`, `size`, `lifetime`, `fadeOut`, `probability`, `attachToEntity`) leaves
  a decal there. Scripts hear of particles only when asked: `sendEvents =
  ParticleEventType.Collision | ParticleEventType.Death` delivers
  `OnParticleEvents(ParticleEventBatch batch)` once a frame to the scripts on the emitter's
  entity (or its nearest parent with scripts), and `notifyHitEntities = true` delivers
  `OnParticleHits(ParticleEventBatch batch)` to the scripts of the entity whose collider was
  touched. `batch.emitter` is the emitter's entity and `batch.events` an array of
  `ParticleEvent` (`type`, `position`, `velocity`, `normal`, `surfacePoint`, `color`, `size`,
  `entity`); they arrive the frame after they happened. `renderMode` `Trail` (`trailLength`, `trailWidthEnd`) or `Ribbon`
  (`ribbonCount` streams, `ribbonSmoothing` `ParticleRibbonSmoothing.None` / `Low` / `Medium` / `High`),
  `lighting` (`ParticleLighting.Volumetric` for smoke), `ambientLight`
  (`ParticleAmbientLight.GlobalIllumination` gives lit particles the scene's bounced light where
  they are) and `lightCount` (brightest particles become point lights) round out the look. `renderMaterial` is what the particles draw, a
  material whose `particleUse` is true, and `emitter.materialInstance` holds this emitter's own
  values of it (`SetTexture("Texture", t)`, `SetColor(name, c)`, `Revert(name)`).
  `blendMode`, `textureMode`, `texture` and `normalTexture` pick among the engine's particle
  materials and set those overrides, and leave the Blend Mode of a material of the project's
  own alone. `customDataX` / `customDataY` (`Curve`) are what a material's Particle Custom
  Data node reads.

- Lines and trails: `LineComponent` (`SetPoints(points)`, `SetPoint(i, p)`, `GetPoints()`,
  `pointCount`, `worldSpace`, `loop`) and `TrailComponent` (`time`, `minDistance`, `emitting`,
  `Clear()`, `edge` with `edgeBase` / `edgeTip` for a blade's arc, `pointCount`). A laser is a
  two-point line with `worldSpace = true` that a script aims each frame:
  `line.SetPoint(0, muzzle); line.SetPoint(1, hitPoint)`. Call `trail.Clear()` after teleporting a
  trail's entity or taking it from a pool. They share the strip settings: `width`,
  `widthOverLength` (`Curve`), `colorOverLength` (`Gradient`), `shape` (`StripShape.Flat` /
  `Rounded` / `Tube`), `alignment` (`StripAlignment`) with `axis`, `uvMode` (`StripUVMode`) with
  `tileLength`, `subdivisions`, `cornerVertices`, `capVertices`, `tubeSides`. Both have `material`,
  `materialInstance` (this renderer's own values of its material's parameters and textures, by
  the names the material gives them: `line.materialInstance.SetColor("Beam Color", Color.red)`;
  the engine's strip material has none), `castsShadow` and `sortPriority`.

## Seeing what a script computes: Gizmos

`Gizmos` draws lines, wire shapes and labels in the scene: an aim, a range, a path, a state.
`DrawLine`, `DrawRay` (as long as its direction), `DrawArrow`, `DrawPath(points, color, closed)`,
`DrawWireBox` (with or without a rotation), `DrawWireSphere`, `DrawWireCapsule`, `DrawCircle(center,
normal, radius)`, `DrawAxes(position, rotation, size)` and `DrawLabel(position, text, color)`. Unity's
`Debug.DrawLine` and `Debug.DrawRay` are `Gizmos.DrawLine` and `Gizmos.DrawRay` here.

```csharp
public override void OnUpdate()
{
    Gizmos.DrawLine(muzzle.position, target.position, Color.red, duration: 0.2f);
    Gizmos.DrawWireSphere(transform.position, range, Color.yellow);
    Gizmos.DrawLabel(transform.position + Vector3.up * 2.0f, state.ToString(), Color.white);
}
```

- A shape without a duration stays until the scripts update again: draw it in every update that
  should show it. A paused game keeps its last frame's shapes. `duration` is in game seconds, so a
  pause and the time scale hold it. Every shape is dropped when play stops.
- `depthTest` (default true) hides a shape behind the scene's geometry; false draws it on top.
  Labels are always on top, at a size that follows the view's height.
- They show in the Game panel while its Gizmos toggle is on and in the Scene panel with its gizmos;
  captures include them. A deployed game draws none, so they never need removing before shipping.
- `viewport_get_debug_draw` lists what is drawn, with the entity and script that drew each shape:
  read it to check a script's numbers instead of judging lines in a capture.
- At most 16384 shapes and 512 labels at once; past that new ones are dropped with one warning.
  `AddSphere` and `AddRay` are the old names, kept for old scripts.

Gizmos outside play: override `OnDrawGizmos` (called on the scripts of every active entity) or
`OnDrawGizmosSelected` (the selected entities only). The editor calls them in every frame, in edit
mode and in play, so a range or a path shows while entities are placed:

```csharp
public override void OnDrawGizmosSelected()
{
    Gizmos.DrawWireSphere(transform.position, range, Color.yellow);
}
```

- Their shapes last one frame, whatever duration they ask for. Only draw in them: a change they make
  is not recorded for undo, and `OnUpdate` and the other game hooks do not run in edit mode.
- The Gizmos menu's Scripts row switches them, as `viewport_set_overlays` does with `script_gizmos`
  and `script_gizmos_selected`. A hook that throws is logged once with its line and skipped until a
  scene is edited, play starts or the scripts reload.

## Random is the engine's

The math types (`Vector3`, `Mathf`, `Random`, `Color`, ...) are in the global namespace, so
`Random` is the engine's `Random` (`Random.Range`, `Random.Float()`). With `using System;`
it hides `System.Random`: write `System.Random` in full, or alias it with
`using SystemRandom = System.Random;`.

## Input is action names, not key codes

`Input.GetAnalogValue("Horizontal")`, `Input.IsPressed("Jump")` and friends resolve
*action names* defined in the project's input settings, not keys. The shipped default
mapping provides `Horizontal`, `Vertical`, `Jump`, `Run`, `Submit`, `Cancel`,
`Mouse X`, `Mouse Y`, `Mouse ScrollWheel`, `Mouse Left`, `Mouse Right`,
`Mouse Middle`. Use those names, or add bindings, rather than inventing a name that
is mapped to nothing - an unmapped action silently reads zero.

Every binding of an action counts: opposing keys held together cancel out, and of
several gamepad bindings the one pushed furthest decides. A stick or trigger bound to
an action also answers `Input.IsDown`, `IsPressed` and `IsReleased`, from half of
its way.

## Cursor lock for mouse look

`Cursor.lockState = CursorLockMode.Locked` keeps the cursor at the center of the
game view and hides it, while `Mouse X` / `Mouse Y` keep reporting motion;
`Confined` keeps it inside the view, `Cursor.visible = false` only hides it. The
request holds only while the game has input (focused window; in the editor, a
running, focused Game view), so it never traps the user. In the editor Escape frees
the cursor until the Game view is clicked, and stopping play resets the request.
Give players the same way out: free it on Escape, take it back on a click.

---

The rules below ship with every project as `.agents/UNRAVEL.md`. They are the same
rules a file-level agent working in the project directory follows, and they are
authoritative for language and asset semantics.
