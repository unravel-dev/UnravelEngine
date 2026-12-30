---
name: unravel-scripting
description: >-
  Covers UnravelEngine C# scripting: script_system, the C++/C# glue and bindings, the engine's C#
  API in engine_data/data/scripts, script builds and reloads, script member serialization, async
  script code, and dotnetpp/clrpp (CoreCLR bridge, icall weaver). Use when exposing an engine
  feature to C#, when scripts do not compile, reload, keep their values or leak a domain, or when
  editing deps/dotnetpp.
---

# Unravel scripting

The engine side of C# scripting (`engine/engine/scripting/`: `script_system`, glue, per-area
bindings), the engine's C# API (`engine_data/data/scripts/`), script member serialization
(`engine/engine/meta/ecs/components/script_component.cpp`), the script library build (the editor's
`packages::build_script_library`), the hosts of C# editor scripts (`editor/editor/scripting/`,
`editor_data/data/scripts/`) and the embedding library `deps/dotnetpp/` (`dotnet::` API, the clrpp
CoreCLR bridge and its managed side). Writing game scripts and the MCP script workflow are in
`editor_data/data/mcp/skills/scripting-api.md` and `editor_data/data/mcp/skills/scripting.md`.

## Gotchas

Glue and API:

- A binding that reaches engine state registers with `script_internal_call(f)`
  (`engine/engine/scripting/ecs/systems/bindings/script_glue_common.h`): off the script thread it
  raises `InvalidOperationException` in C# and returns a default. `dotnet_internal_call(f)` is only
  for calls safe on any thread (logging).
- Engine code reaches the runtime through `dotnet::` (`<dotnetpp/dotnetpp.h>`); converter
  specializations live in `dotnetpp_backend::managed_interface`. The build forces
  `DOTNETPP_BACKEND=coreclr` (`deps/dotnetpp/CMakeLists.txt`) and monopp is not built; the backend
  `#if`s that exist stay where they are.
- A `string[]` of an internal call or a managed method binds as `std::vector<std::string>` on both
  backends (`clr_array.h`, `mono_array.h`); a null element reads as an empty string.
- Blittable payloads mirror a managed struct field for field (`script_system::frame_update_data`,
  `ui_event_payload`, the POD converters in `script_interop.h`): change both sides together.
- A script API extends the engine's own object instead of adding parallel value types or
  per-property parameters: per-draw material values are a `MaterialInstance` made from a material
  (`new MaterialInstance(material)`, passed as `materialInstance:`). Before building an API the user
  described in words, show the two or three lines a script would write and confirm them. Material
  instance semantics: `unravel-materials`.
- Public C# under `engine_data/data/scripts/` (outside `samples/` and `test/`) carries XML docs:
  `summary`; `param` and `returns` on methods; a summary per enum value. `scripts_api_search` serves
  them (`ApiIndex.cs`). A public signature change breaks user projects.
- Never expose a raw native pointer to C#: pass entity ids, asset uids or handles the glue resolves
  per call (`get_entity_from_id`).
- A binding reaches an entity through `get_entity_from_id` and a component through
  `safe_get_component<T>`, destroys through the destroy bindings, and finds and makes entities in
  `get_script_scene()` (`script_glue_common.h`): the game scene, or the scene whose authoring code runs
  (gizmo hooks, OnValidate, a command: an open prefab's). A binding that reads `ecs::get_scene()`
  itself misses the prefab and fails with "The entity is gone".
- C# knows no entity by id 0 alone (`Entity.Invalid`), never `entt::null`: an id goes to C# through
  `to_script_entity(handle)` and comes back through `from_script_entity(registry, id)`
  (`script_interop.h`), or `target == Entity.Invalid` is false for a reference nobody set. Id 0 is a
  reserved entity of every scene, so a handle made from it without the helper is valid.
- An exception a script throws is logged with `script_system::log_script_exception(e, script, owner)`,
  in C# with `ScriptComponent.Describe()` or `DescribeOwner(script)`, so the line names the script and its entity.
- The script scene observer (`script_scene_observer.h`) hears those calls, and
  `scene_change_recorder` builds an undo step from them alone. A binding that writes scene state any
  other way is missed by the record; the recorder's `check_whole_scene` names such a write (suite
  "scene change recorder"). Scene loads are refused while a record runs.
- In edit mode the editor runs the scripts' OnValidate and gizmo hooks
  (`editing_manager::on_frame_run_script_hooks`, last in the frame update; the gizmo hooks in play
  too), menu commands, and editor scripts. Which callbacks a type overrides is read from its declared
  methods (`script_system::get_script_hooks`), never by calling it.
- A callback that costs something to serve gets a `script_system::script_hook` bit, and the engine does its work
  only for scripts that override it. Contacts, animation states and root motion go through marks a script component
  keeps on its entity (`script_component::update_marks`), so the physics step and the animation's pool threads see
  who listens without asking C#. An entity without scripts is answered for by its nearest parent with some
  (`find_script_receiver`).

Script members:

- A script's saved members are its public non-static fields and settable properties without `[Hide]`,
  and its get-only dictionaries, which a load fills in place. Another get-only property is neither saved
  nor loaded, and its getter never runs for either: it may need state the script has only in play.
- A load over a live script (a prefab replay, `load_script_values`) touches only what the document has and
  the path filter lets through: no getter runs and no null member gets an object for the rest. A save
  leaves null members out; `load_script_values` reads a missing one as null, a scene or prefab load does not.
- An asset reference is never rewritten in place: scripts may share the object. `set_script_asset` gives
  the member a new one.
- Member loads stay on `try_load`; `load_mono_member` catches only what fails around it (assigning
  the value), so one bad member keeps its value and the entity's other members and scripts load.
- Arrays and lists load as the element type the member declares (`try_load_mono_collection`), and
  dictionaries into the dictionary the member holds; a type name saved in the file is never resolved.
- Type lookup by name takes full names only (`FindType` in
  `deps/dotnetpp/dotnetpp/clrpp/managed/Bridge.Runtime.cs`, `script_system::get_type_by_fullname`):
  CoreLib's `Vector2/3/4`, `Quaternion`, `Random` and `Range` collide with the engine's global types.
  Never add a simple-name fallback.
- A new type for script members (an asset type, a math type) needs entries in the serializer, the
  Inspector, the drawers and MCP: [add-script-api.md](add-script-api.md).

Builds and reloads:

- The engine owns no compiler: the editor installs its script build through
  `script_system::set_library_builder`; the player only loads prebuilt libraries.
- `library_files_mutex` (`script_system.cpp`) guards every build's fixed temp outputs and the copies
  into place, for all protocols. `copy_compiled_lib` runs under it: never lock inside it.
- Libraries are registered (`script_system::register_library`): `engine` and `app` are seeded, and the
  editor adds `editor` and `app-editor` (`asset_compiler::register_editor_script_libraries`). A library
  has a protocol, a folder name and its references: a script belongs to the library whose folder name
  is a folder of its key at any depth (`get_script_library`), else to its protocol's. Its files are
  keyed under its protocol (`app:/compiled/app-editor-script.dll`), and a build waits while one of its
  references is scheduled, queued or compiling (`is_waiting_for_references`).
- The project's libraries can have parts: a package with Own Script Library builds into
  `app.<package>-script.dll` beside `app-script.dll` (`script_system::get_library_part_file`), before the
  scripts that use it. `load_library` loads a library with its parts, so code that looks through the game's
  types walks every assembly it returns. A part whose inputs did not change is not compiled again.
- A library whose build is still running is queued again, never stacked; a finished build reloads only
  while its version (`build_versions_`) is still the library's latest.
- While play is active, builds of `engine` and `app` stay queued (`take_queued_script_libraries`) and
  run when play ends: a script changed in play acts only after it. The editor's libraries still build.
- A scheduled build waits until the asset manager holds every `.cs` the asset database lists
  (`is_waiting_for_sources`, at most `SOURCE_WAIT_LIMIT`): each file arrives after its own compile job.
- Play start skips a library's build when `is_library_current`: the last build succeeded in the same
  debug mode, from the same source generation and sources stamp (paths and write times), against the
  installs of its references it was built with, and its dll exists. `install_library` moves a build to
  the compiled key and counts an install, so a new engine library makes the app's out of date. Any
  other build input bumps the generation through `set_needs_recompile`.
- A library moves with its pdb, mdb and xml (`copy_compiled_lib`), and a companion the source lacks is
  removed at the destination. Exceptions name the script line only when the pdb lies beside the dll.
- The editor's build always writes a pdb (`has_companion_files` in
  `editor/core/asset_compiler/script_library_build.cpp`): `get_script_source_file` finds a type's file by
  `[ScriptSourceFile]`, then the pdb (`ScriptSources.cs`), then the protocol's only script named after
  the type. Deploy drops pdbs unless `deploy_debug_symbols`.
- A recompile of `engine` or `app` reloads every scene, so every script's values round-trip through
  save and load; what that does to handles and undo: `unravel-ecs-component`, "Scenes".
- A static in a surviving assembly that holds script instances, script `Type`s or delegates pins the
  unloaded app context: mark its class `[AutoStaticsCleanup]`. Read
  [domain-unload.md](domain-unload.md) for an unload that reports a leak.
- C# custom editors, property drawers, editor windows and their agent layouts:
  [editor-scripts.md](editor-scripts.md), before changing `editor/editor/scripting/` or
  `editor_data/data/scripts/`.

Libraries among a project's assets (`.dll`, `.so`, `.dylib`; `editor/core/asset_compiler/project_libraries.h`):

- Their header tells what runs them (`read_library_kind`), never their name or folder. One below a folder
  named `Editor` serves the editor scripts alone.
- Every script of the project builds against the .NET ones. A build puts them into a folder beside its output
  and this computer's native ones into `native/` in it (`install_libraries`), and fails when one cannot be
  copied. `install_library`, which runs once the old domain is unloaded, moves that folder to `app-plugins/`
  beside `app-script.dll` when it moves the build itself. `load_library` makes both folders search paths of
  the domain. The game loads them the same way, and nothing there is loaded as an asset.
- Scripts find a library by its file name. Of two with one name they get the first by key, and editor
  scripts get the game's before the editor's (`list_shadowed_libraries`; a build warns about the others).
- A deploy puts those of its own platform beside the script library it builds, and never the editor's copies
  (`is_editor_plugin`, `editor/core/deploy/protocol_data.cpp`). An Android package carries native ones as
  its own (`jniLibs`), and a browser game loads none. The audit rule `script.native_library_missing` names a
  profile whose platform has no file.
- Script components declared in a .NET library cannot be added to entities: only the script libraries are
  searched for them.
- A native library stays loaded until the program ends, so a changed one needs an editor restart.

Async script code:

- Never block the script thread on async code (`.Result`, `.Wait()`): the continuation needs that
  thread, so the game freezes. Awaitables are not pooled. Model and rules:
  [async-scripts.md](async-scripts.md).

Saves and preferences:

- In the web player a save or a preference written as a tab closes is lost (IndexedDB cannot commit
  while the page unloads), by the user's choice; the docs of `Saves`, `Preferences` and
  `OnApplicationPause` and `UNRAVEL.template` tell scripts to save when the progress changes. Keeping
  close-time writes needs a synchronous store (localStorage), a design the user has to ask for.

dotnetpp:

- The icall weaver (`deps/dotnetpp/dotnetpp/clrpp/managed/Weaver.cs`, Mono.Cecil) rewrites the dll and
  pdb inside the script build, never at load: a game with prebuilt libraries does not need Cecil. It
  strips the pdb's TypeDefinitionDocuments records, which Cecil's round trip corrupts; any other
  per-type debug info Cecil reads lazily during Write lands on another type.
- The weaver takes the build's reference folders (`weave_assembly(path, references)`): an enum argument
  of an attribute (`[ShowIf("mode", SomeEngineEnum.Value)]`) is read from the assembly that declares
  it, else it fails with "Failed to resolve assembly".
- A new bridge export redeploys `Clrpp.Managed.dll` and the native bridge together
  ([domain-unload.md](domain-unload.md), "Bridge files").

## How it works

- Script thread: `script_system::init` records it (`get_script_thread_id`). Updates run in the frame
  events at `frame_update_priority::scripts` and `scripts_late` (`engine/engine/events.h`);
  `on_frame_begin` sets the managed `Time` before physics runs FixedUpdate and collision callbacks.
  Play hooks: `on_play_begin` -1000, `on_play_end` 1000, `on_pause` 100, `on_resume` -100.
- Domains: the engine library (`engine:` scripts, `Unravel.Core`) and the app library (`app:`
  scripts) load into separate collectible contexts; an app type shadows an engine sample of the same
  name (`append_engine_scriptable_component_types`). `events::on_script_library_loaded` and
  `on_script_library_unloading` are raised for each.
- Native components reach C# through `native_comp_lut::register_native_component` in
  `bindings/scene_bindings.cpp`, the list of what is exposed, and one `register_*_script_bindings()`
  per area (`bindings/script_bindings.h`). Left out because another API covers them: `tag_component` /
  `layer_component` (`Entity.name`, `Entity.tag`, `Entity.layers`), `prefab_component` /
  `prefab_id_component` (`Prefab` assets and `Scene.Instantiate`), `root_component` /
  `active_component` (active is on `Entity`), `script_component` (hosts user `ScriptComponent`
  subclasses).

## Procedures

- Expose an engine feature, a component or a value type to C#: [add-script-api.md](add-script-api.md).
- Domain unload, `[AutoStaticsCleanup]`, leak reports, bridge files: [domain-unload.md](domain-unload.md).
- Async model, cancellation and the pump: [async-scripts.md](async-scripts.md).
- Editor scripts, their hosts and layouts: [editor-scripts.md](editor-scripts.md).
- Requirements: a .NET SDK at or above `CLRPP_DOTNET_VERSION` (10.0, forced in
  `deps/dotnetpp/CMakeLists.txt`) on `PATH`; `dotnet --info` lists it. The editor starts the newest
  .NET 10 runtime of the roots clrpp searches (`DOTNET_ROOT` alone when set, else the system folders
  and `~/.dotnet`) and compiles with an SDK of that root; when none will do, script_system fails the
  start with install steps for the platform (`engine/engine/scripting/ecs/systems/dotnet_install_help.cpp`).

## Verify

- Build `engine` and `editor`; the engine tree's build also builds and deploys `bin/clrpp/`.
- `unravel-tests --suite "script bindings"` checks that every C# internal call is registered. No
  suite drives scripts. Smoke in an editor over MCP: write a script
  (`scripts_set_sources_batch`), wait for the build (`scripts_get_compile_status` with `wait`), attach
  it, set a member, save, reopen the scene in a fresh editor and read the member back, enter and leave
  play, then recompile and check the log for an unload leak report.
- Custom editors, drawers and windows: [editor-scripts.md](editor-scripts.md), "Verify".
- dotnetpp changes: its own suite, [domain-unload.md](domain-unload.md) "Testing dotnetpp".

## Entry points

| Purpose | Path |
|---------|------|
| Script system: domains, builds, events, callbacks | `engine/engine/scripting/ecs/systems/script_system.h` |
| Glue entry, internal call registration | `engine/engine/scripting/ecs/systems/script_glue.cpp`, `engine/engine/scripting/ecs/systems/bindings/` |
| POD converters | `engine/engine/scripting/ecs/systems/script_interop.h` |
| Script member save and load | `engine/engine/meta/ecs/components/script_component.cpp` |
| Script component | `engine/engine/scripting/ecs/components/script_component.h` |
| C# component base, async scope | `engine_data/data/scripts/scene/components/ScriptComponent.cs` |
| Script library build | `editor/core/packages/package_libraries.h` (`build_script_library`), over `editor/core/asset_compiler/script_library_build.h` |
| .NET and native libraries of a project | `editor/core/asset_compiler/project_libraries.h` |
| `dotnet::` API | `deps/dotnetpp/dotnetpp/dotnetpp/dotnetpp/dotnetpp.h` |
| CoreCLR bridge, managed side | `deps/dotnetpp/dotnetpp/clrpp/clrpp/clr_bridge.cpp`, `deps/dotnetpp/dotnetpp/clrpp/managed/` |
