---
name: scripting
title: C# scripting workflow
description: The script lifecycle - list types, create from template, edit sources, wait for the build, attach by type name as component Script, and configure public fields with their exact C# types - plus the edit-mode code scripts add to the editor - gizmo hooks, and [ContextMenu] and [MenuItem] commands that run as one undo step.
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
   PhysicsMaterial, AudioClip, Font: a key such as app:/data/Prefabs/Enemy.pfb,
   or null), strings and enums by value name. Undo puts the fields back.
7. An entity can carry several scripts of one type. script_index (from 0, as
   the entity summary numbers them) picks one for the property tools and
   scene_remove_components_batch; it defaults to the first.
8. scripts_invoke calls a method on an attached script while playing
   (testing a handler without clicking through the game). In edit mode run
   methods marked as commands with scripts_run_command (below).

## Gizmo hooks: the script code edit mode runs

OnDrawGizmos (every active entity) and OnDrawGizmosSelected (the selected
entities) are called by the editor in every frame, in edit mode and in play:
a script draws its ranges, paths and targets there with Gizmos, and they show
while entities are placed. scripts_list_types {"details":true} names the hooks
each type overrides. viewport_get_debug_draw lists what they drew (source
gizmo, with the entity and script), and viewport_set_overlays script_gizmos /
script_gizmos_selected switch them for a capture. Only draw in these hooks:
what they change is not recorded for undo.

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

## Do

- Fetch `scripting-api` first, and copy from `engine:/data/scripts/samples/`
  rather than starting a gameplay script from scratch.
- Read existing source before editing it; write whole files, not diffs.
- Recompile once per batch of source edits (the default), not per file.
- Test behavior in play mode (verification skill); script update logic does
  not run in edit mode.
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
