---
name: unravel-ecs-component
description: >-
  UnravelEngine ECS on EnTT: components, reflected fields, systems, scenes, entity
  destruction, transforms, frame events and play mode. Use when adding or changing a
  component or field, wiring a system into the frame, destroying entities, loading scenes
  (additive, persistent), writing per-entity parallel passes, or changing behavior between
  edit, splash, running and paused play.
---

# Unravel ECS and components

Components, their meta and serialization, systems, scenes and the frame and play-mode
contracts. Owns `engine/engine/ecs/`, `engine/engine/meta/ecs/`, `engine/engine/play_mode.*`,
`engine/engine/events.h` and the bootstrap in `engine/engine/engine.cpp`. Domain components
and systems live with their area (`engine/engine/<area>/ecs/`), the meta and serialization of
every component in `engine/engine/meta/ecs/components/`; prefab statements and override paths
belong to `unravel-prefabs`, C# mirrors to `unravel-scripting`, inspectors and undo to
`unravel-editor-panel`.

## Gotchas

### Components, meta, serialization

- A component is listed in up to three tuples in
  `engine/engine/meta/ecs/components/all_components.h`: `all_serializeable_components` (scene
  and prefab save/load, cloning, checkpoints), `all_inspectable_components` (inspector,
  hierarchy search, gizmos, component icons) and `all_addable_components` (the Add Component
  menu and the MCP component tools, which add the Test component in developer builds:
  `offered_components`). Core components the user cannot add (id, tag, layer,
  transform, prefab links) stay out of the last one.
- `SAVE` / `LOAD` write every field with `try_save` / `try_load` under the exact name the
  field is reflected with (`entt::attribute{"name", ...}`), at the same nesting (a reflected
  group is a node of that name): a prefab override and an edit of several entities point at a
  value by its Inspector row, whose path is those names. A value saved under another name or
  at another level loses its override at the next resync and is never marked as differing.
  The case "every writable row of a component a user can add is saved under the name the row
  has" (suite `ecs serialization`) checks every addable component. An empty body saves
  nothing; nothing is serialized from reflection on its own.
- A value is saved by the type that owns it, in that type's node (user rule): the camera
  saves its projection settings, a shadow filter its offsets. When a row's path and the saved
  path differ, move the row, not the value: reflect it on the owning type and expose that
  object on the component as a `flattable` property with a setter (`camera` on
  `camera_component`, `light` on `light_component`), so the Inspector lists the rows as the
  component's own and their paths go through the owner's node. A prefab statement recorded at
  the row's earlier path is read inside the member (`get_current_component_path` in
  `engine/engine/meta/ecs/components/prefab_component.cpp`), and MCP answers a call that names
  the row on the component with its spelling inside the member.
- A key a document held before a rename is read with
  `try_load_former(ar, name, ser20::make_nvp(former_key, value))`
  (`engine/core/serialization/serialization.h`): the value is read under the path of the
  property it now is, so an override on the row also holds against a file not saved since
  (the layer rows in `engine/engine/meta/ecs/components/camera_component.cpp`).
- A load under a path filter (prefab replay, editing several entities) leaves out the list
  elements it does not list: the engine's vector loads for `iarchive_associative_t`
  (`associative_archive.h`) and `iarchive_binary_t` (`binary_archive.h`) step the reader over
  them. ser20's own load leaves them unread, which shifts every later element onto the skipped
  one's data; keep those headers included where vectors load from documents.
- A path filter names parts of values (`offset/x`), so a load under it starts from the value
  there is, not from a default one. An entity link is read whole once its member is let through
  (`LOAD(entity_handle_link)`): a part of one resolves to nothing or makes an entity.
- A `std::array` member has no count, so a document holds it as an object with members
  `value0`, `value1`, ... The engine's array saves and loads in the same two headers give each
  element that name, so its path is `channels/value0/keys[1]`; ser20's own read them in order
  with no path, and a filter that lists an element finds nothing.
- A `LOAD` that reads a list, vector, color, range or struct into a local and hands it to a
  setter starts the local from the component (`auto shapes = obj.get_shapes();`,
  `math::vec3 anchor = obj.get_anchor();`): from an empty one, every element or member a
  filtered load leaves out comes back as a default (an edit of X carried to another entity
  resets its Y and Z). A value read only to decide whether the rest loads (`settings_version`)
  is read under `serialization::path_context_pause`: a filter that leaves it out would
  otherwise drop the whole load.
- Instantiate both archives: `SAVE_INSTANTIATE` for `ser20::oarchive_associative_t` and
  `ser20::oarchive_binary_t`, `LOAD_INSTANTIATE` for `ser20::iarchive_associative_t` and
  `ser20::iarchive_binary_t`. Both read by name: a field goes anywhere in the body, an absent
  one keeps its value, and code does not branch on the archive. Override paths name a vector's
  components (`position/x`) although a binary document packs them into one value.
- The type's `"name"` attribute is the key a scene stores the component under (`<name>` and
  `has_<name>`, `component_keys` in `engine/engine/meta/ecs/entity.cpp`). Renaming it orphans
  the component in every saved scene and prefab. `"pretty_name"` is what the Add Component menu
  shows and what MCP tools address the component by; `"category"` is its menu path, nested with
  `/` (`Rendering/Post Processing`).
- A renamed field keeps its old key as `entt::attribute{"former_name", "old_key"}`: prefab
  statements (`engine/engine/meta/ecs/components/prefab_component.cpp`) and MCP property
  lookups map it through `entt::find_renamed_property`, and the component's `LOAD` reads the
  former key when the new one is missing (`load_property` in
  `engine/engine/meta/ecs/components/particle_emitter_component.cpp`).
- A setting another component already has takes that component's key, pretty name and accessors
  (`auto_play` on the Audio Source and the Video Player).
- A component added in play by a load (a scene or prefab loaded in play) gets its play hook with its default values
  and loads its fields after (`get_or_emplace`, then the load, in `entity.cpp`): a setting that decides what play
  does at its start, Auto Play, is read at the first update, not in the hook
  (`audio_source_component::start_autoplay`).
- A nested struct field needs its own `REFLECT` and `SAVE` / `LOAD` (`named_anim` in
  `engine/engine/meta/ecs/components/test_component.cpp`).
- A reference to an entity is saved with `save_entity_reference` / `load_entity_reference`
  (`engine/engine/meta/ecs/entity_reference.hpp`), whose serializer needs the save or load context of an entity
  save. A component saved or loaded on its own gets it from `component_save_scope` / `component_load_scope`
  (`engine/engine/ecs/components/basic_component.h`), as `component_meta` does; a test that calls `try_save` /
  `try_load` on such a component opens them too, or the serializer asserts in Debug and reads no context elsewhere.
- Reflection registers at static initialization of any translation unit that includes the
  `REFLECT_EXTERN` header; a component's meta `.hpp` is included from `all_components.h`, which
  is how the editor, the player and the tests all see it.
- A field type that needs `==`, `<` or a hash gets it on the type as a hidden friend, never as a
  special case in one caller.
- An owned component (`component_crtp<T, owned_component>`) is stamped with its owner by an
  `on_construct` hook and an `on_update` hook: `replace`, `emplace_or_replace` and `patch`
  assign a whole object, owner included, and fire only `on_update`.
- Registry hooks are connected per registry in `scene::scene` (`engine/engine/ecs/scene.cpp`).
  Every scene (table in "How it works") has its own registry, so a hook connected only to
  `ecs::get_scene()` misses the others. Hooks that only hold during play (audio) connect in
  `on_play_begin` and disconnect in `on_play_end`.
- Pass and keep an `entt::handle`, not a bare `entt::entity`, which does not say whose registry
  it belongs to.
- A new dirty-flag consumer takes a slot in `dirty_ids`
  (`engine/engine/ecs/components/basic_component.h`): one numbering of 32 slots shared by every
  component, so a slot means the same consumer wherever it is read.
- `basic_component.h` includes `ecs.h`, which includes `scene.h`: `scene.h` must not include a
  component header (`component_crtp` ends up undefined). Types both need go in a
  dependency-free header such as `engine/engine/ecs/scene_group.h`.

### Entity lifetime

- Destroy scene entities with `scene::destroy_entity`. A raw `registry.destroy()` or
  `handle.destroy()` skips the `on_pre_destroy` announcement, so contacts, scripts and other
  per-entity state get no chance to settle. Bulk teardown (unload, play end, scratch entities)
  runs inside `scene::scoped_destroy_suppression`.
- An `on_destroy` hook touches only its own component: EnTT removes the dying entity's
  components in reverse pool-registration order (whichever storage was created first), and
  adding or removing components on it is undefined behavior. Cross-component teardown subscribes to `on_pre_destroy(registry)` (`scene.h`),
  which runs children before parents with everything intact. A subscriber mutates its own state
  before notifying anyone and is idempotent: a slot may destroy the announced entity again.
- An invariant readers rely on ("an entity with X is listed in Y") is written where Y is
  established. A cleanup gated on a state transition misses the entities that never made that
  transition, and their stale state stays.
- Memory a later reader uses (bgfx creates buffers on its render thread, a job runs after the
  frame) is shared, not copied and not referenced raw: `gfx::eviction::backing_buffer` with
  `make_backing_ref` (`engine/core/graphics/eviction.h`) hands bgfx a reference that its
  release callback drops. A copy is the fallback only where the owner cannot hold a shared
  buffer.

### Frame order and systems

- Frame-event order between systems is `frame_update_priority` in `engine/engine/events.h`,
  higher first; a `connect` without a priority uses 0. A real ordering need gets a named value
  there. Slots of one priority run in registration order, which depends on whether a system
  connects in its constructor (`engine::create` order) or in `init()` (`init_systems` order);
  the two orders differ, so nothing relies on it. Who connects to an event, and where:
  grep `\.connect(sentinel_`.
- Per-scene systems do not connect to `on_frame_update`: `rendering_system::on_frame_update` and
  `on_frame_before_render` call them for one scene, and the hosts call those for each scene they
  show at `scene_systems` (`game_panel` and `scene_panel` in the editor, `runner` in the player).
  A new per-scene system is called from there.
- `seq::update(delta_t::zero())` after `on_frame_update` in `engine.cpp` does not repeat the
  `seq::update` before it: it starts the actions queued during the update in the same frame and
  advances nothing.
- Frame listeners take `const frame_times&` (`engine/engine/frame_times.h`) and pick the
  clock: `scaled` for gameplay, rendering, physics, animation and particles; `unscaled` for
  script unscaled time and audio fades; `real` for editor UI and editor timers. `scaled` and
  `unscaled` are zero on the first running frame and while paused; a frame step advances them
  by `play_mode::FRAME_STEP_SECONDS`. Frames outside the loop use `frame_times::make_uniform`.
- Systems connect slots with their `sentinel_` (`std::shared_ptr<int>`), which disconnects
  them when the system goes.

### Transforms and parallel passes

- Local transform setters skip the dirty mark only for a bit-identical value
  (`is_same_placement` in `transform_component.cpp`); global setters early-out within
  `math::epsilon<float>()`; physics passes its own epsilon to
  `set_position_and_rotation_global`. Do not add an epsilon to the local path: an incremental
  writer (root motion) can move less than any epsilon per step and would stop. Noise filters
  belong to a caller whose writes are absolute.
- Global transforms resolve lazily on first read, unsynchronized. Before a parallel pass whose
  tasks read `get_transform_global()` of entities that may share an ancestor, call
  `transform_component::resolve_shared_ancestors()` for each of them on the calling thread
  (`model_system.cpp`, `particle_system.cpp`).
- Parallel loops include `engine/core/concurrency/parallel.h` and nothing else:
  `poolstl::for_each_entity_par(parallel, view, fn)` for an EnTT view (its iterators are
  forward-only, which poolstl would re-walk per chunk), `poolstl::for_each_par_if` for
  containers. A pass that checks every entity and creates or destroys a few picks them with
  `poolstl::pick_entities_par`, then works on those serially (`model_system::on_frame_update`).
  Never name `std::execution` or include `<execution>`; a loop inside a parallel range passes
  `false`.

### Scenes

- Play start, play end and a recompile of the `engine` or `app` scripts checkpoint every scene in
  `scene::get_all_scenes()`, editor-private ones included, reload the script libraries, load the
  scenes back as new entities and clear the undo history
  (`editor/editor/editing/editing_manager.cpp`). A recompile of the editor's own script libraries
  touches no scene.
  - The game scene is not saved at play end: it returns to its state at play start.
  - With `settings.splash.enabled`, the game scene loads in `on_play_begin`, after the splash.
  - An `entt::handle` kept into any scene names nothing afterwards: check it on each use and
    rebuild (`material_graph_scene_preview.cpp`), or find the entity by component or by its
    `id_component` uuid.
- Scene groups (`engine/engine/ecs/scene_group.h`) tag roots: 0 main, 1 persistent, 2 and up
  additive, never reused; a child follows its root. `load_from` and `reload` keep persistent
  roots (`unload_except_persistent`); `unload_group` and partial teardown go root by root
  through `destroy_entity`, so survivors get their contact exits.
- Scene switches and reloads asked for by scripts go through `scene_load_queue`
  (`script_system::get_scene_loads`): of the switches that wait together only the last is made, and a scene is
  reloaded once. An additive load stays out of it and always happens, since its scripts can make what they bring
  persistent. The frame loop runs the script queue twice, so two switches can still share a drawn frame (a scene
  whose OnCreate loads the next).
- `scene::load_from` holds the outgoing cameras' pipelines until the next scene is loaded, so its cameras share
  their programs. bgfx frees a destroyed program's handle only after the frame and holds 1024; one camera
  uses about 400.
- Entities loaded or instantiated while the simulation runs get their play begin from
  `on_load_callback` in `scene.cpp` (`rendering_system::on_play_begin(entities, dt)` and
  `script_system::on_play_begin(entities)`). Per-entity play-begin work of a new system goes
  into that path as well as into `on_play_begin`.
- `unravel-tests` runs `engine::create` and initializes only `threader` and `asset_manager`:
  suites load and instantiate with `call_callbacks = false`.

### Play mode

- Gate simulation steps on `play_mode::is_simulation_running()` and `is_simulation_paused()`.
  `is_active()` only tells play from edit mode: it is true during the splash and while paused.
- What the splash, a pause, a frame step and an early stop change, event order and the editor
  facade: [play-mode.md](play-mode.md).

## How it works

- Scenes in a running editor, each with its own `entt::registry`:

  | Scene (tag) | Owner | Driven by |
  |-------------|-------|-----------|
  | `game` | `ecs::get_scene()` | `game_panel::on_frame_update` every frame |
  | `scene_panel` | `scene_panel` (editor camera and editor-only entities) | `scene_panel::on_frame_update` while visible |
  | `prefab_scene` | `editing_manager` (prefab mode) | `scene_panel` while in prefab mode |
  | `prefab_diff_scene` | `prefab_override_context` | the inspector, for prefab comparisons |
  | previews | material graph preview, thumbnails, the prefab inspector | their owners |

- `engine::deinit` unloads the game scene while every system is still up, then tears the systems
  down.
- Destruction: `scene::destroy_entity` announces the subtree on `on_pre_destroy`, then
  destroys; `transform_component::on_destroy_component` recurses into children with a raw
  destroy, already announced. `scene::unload` clears joints, ragdolls, bodies, character
  controllers and scripts before the untyped `clear()`.

## Procedures

- New component end to end: [add-component.md](add-component.md).
- Behavior that differs between edit, splash, running and paused: [play-mode.md](play-mode.md).
- New system:
  1. Add it to the context in `engine::create`, initialize it in `init_systems` and
     deinitialize it in `deinit` in reverse order, and remove it in `engine::destroy`.
  2. A per-scene system: call it from `rendering_system::on_frame_update` or
     `on_frame_before_render`, and from `rendering_system::on_play_begin` when it has
     per-entity play-begin work.
  3. A global system: connect frame events with a named `frame_update_priority` value when
     its order matters, and its play events at a priority that places it against
     `script_system` ([play-mode.md](play-mode.md)).
  4. Hooks on its components go into `scene::scene`.

## Verify

- `unravel-tests --suite serialization` ("ecs serialization / prefabs / cloning") for any
  component, field or SAVE/LOAD change; `--suite "scene groups"` for scene loading and
  groups; `--suite "physics contacts / destroy funnel"` for destruction order;
  `--suite "transform math"` and `--suite "render change"` for transform and dirty-flag work.
- Editor smoke: "Done when" in [add-component.md](add-component.md), and enter and leave play
  with the splash on and off.

## Entry points

| File | Why |
|------|-----|
| `engine/engine/ecs/components/basic_component.h` | `component_crtp`, `owned_component`, `component_meta`, `dirty_ids` |
| `engine/engine/ecs/scene.h` | scenes, `destroy_entity`, `on_pre_destroy`, groups |
| `engine/engine/ecs/components/transform_component.h` | transforms, lazy resolve, `root_component`, `active_component` |
| `engine/engine/play_mode.h` | phases and simulation queries |
| `engine/engine/rendering/ecs/systems/rendering_system.cpp` | per-scene system driver |
