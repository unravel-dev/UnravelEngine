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
`compile<script_library>`) and the embedding library `deps/dotnetpp/` (`dotnet::` API, the clrpp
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
  `safe_get_component<T>`, destroys through the destroy bindings and makes entities in
  `get_script_scene()`: the script scene observer (`script_scene_observer.h`) hears those, and
  `scene_change_recorder` builds an undo step from them alone. A binding that writes scene state
  any other way is missed by the record; the recorder's `check_whole_scene` names such a write
  (suite "scene change recorder"). Scene loads are refused while a record runs.
- The gizmo hooks (`OnDrawGizmos`, `OnDrawGizmosSelected`) are the only script code the editor runs
  in edit mode: `editing_manager::on_frame_draw_script_gizmos` calls `script_system::draw_gizmos` on
  the edited scene every frame at `frame_update_priority::script_gizmos`, in play too. Which hooks a
  type overrides is read from its declared methods (`get_gizmo_hooks`), never by calling it; their
  shapes go through the debug draw list's gizmo pass (one frame, the pass's scene). A hook that throws
  is skipped until the editor's edit revision changes, play starts or the libraries reload, and each
  exception text logs once.
- Bindings reach entities through `get_entity_from_id` and the finds through `get_script_scene()`
  (`script_glue_common.h`): the game scene, or the open prefab's while its gizmo hooks run. A binding
  that reads `ecs::get_scene()` itself misses the prefab, and its hook fails with "Entity is invalid."

Script members:

- A script's saved members are its public fields and public properties (not static, no `[Hide]`). A
  public get-only property fails on every load ("did not load and keeps its current value"): make it
  internal or protected, or give it a setter.
- Member loads stay on `try_load`; `load_mono_member` catches only what fails around it (assigning
  the value), so one bad member keeps its value and the entity's other members and scripts load.
- Arrays and lists load as the element type the member declares (`try_load_mono_collection`), and
  dictionaries into the dictionary the member holds; a type name saved in the file is never resolved.
- Type lookup by name takes full names only (`FindType` in
  `deps/dotnetpp/dotnetpp/clrpp/managed/Bridge.Runtime.cs`, `script_system::get_type_by_fullname`):
  CoreLib's `Vector2/3/4`, `Quaternion`, `Random` and `Range` collide with the engine's global types.
  Never add a simple-name fallback.
- A new member type (an asset type, a math type) needs a save and a load entry in
  `script_component.cpp`, a widget in `editor/editor/hub/panels/inspector_panel/inspectors/inspector_script.cpp`,
  an asset field drawer in `editor/editor/scripting/custom_editors.cpp` and a conversion in
  `editor/editor/system/mcp/mcp_component_utils.cpp` (add-script-api.md).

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
- A library whose build is still running is queued again, never stacked; a newer
  `compilation_version` drops the reload of an older build.
- A scheduled build waits until the asset manager holds every `.cs` the asset database lists
  (`is_waiting_for_sources`, at most `SOURCE_WAIT_LIMIT`): each file arrives after its own compile job.
- Play start skips a library's build when `is_library_current`: the last build succeeded in the same
  debug mode, from the same source generation and sources stamp (paths and write times), against the
  installs of its references it was built with, and its dll exists. `install_library` moves a build to
  the compiled key and counts an install, so a new engine library makes the app's out of date. Any
  other build input bumps the generation through `set_needs_recompile`.
- A library moves with its pdb, mdb and xml (`copy_compiled_lib`), and a companion the source lacks is
  removed at the destination. Exceptions name the script line only when the pdb lies beside the dll.
- The editor's build always writes a pdb (`params.debug_symbols` in
  `editor/core/asset_compiler/asset_compiler.cpp`): `get_script_source_file` finds a type's file by
  `[ScriptSourceFile]`, then the pdb (`ScriptSources.cs`), then the protocol's only script named after
  the type. Deploy drops pdbs unless `deploy_debug_symbols`.
- A recompile reloads every open scene through a checkpoint (`editing_manager::on_script_recompile`):
  undo history is cleared, scripting is unloaded before the domains, and every script's values
  round-trip through save and load. Scene handles taken before it are stale (`unravel-ecs-component`).
- A static in a surviving assembly that holds script instances, script `Type`s or delegates pins the
  unloaded app context: mark its class `[AutoStaticsCleanup]`. When an unload reports a leak, read the
  roots the report names before adding a cleanup. Details: [domain-unload.md](domain-unload.md).
- C# editor windows hold objects of library types: `editor_window_host` drops every window (OnDisable,
  then its fields are kept) before any script library unloads and makes the open ones again after an
  editor library loads. A window whose type no library holds closes only once the libraries are
  settled (`are_libraries_settled`); inside a build's own `on_script_recompile` that build still counts
  as running, so the check repeats at frame end (`recheck_windows`). A close a window's own OnDisable
  asks for is the drop under way (`window::is_dropping`).
- A custom editor draws its rows one `PropertyField` at a time, each an `inspect_var` of the whole
  script filtered to one member. The Inspector's member walk takes the type's members from
  `get_script_member_listing` (`inspector_script.cpp`), listed once per libraries version and looked up
  by name: a walk that calls `get_fields` / `get_properties` per draw made a 200-row editor 7 times
  slower than the default rows. Every editor library load and unload bumps
  `script_system::get_libraries_version` (`set_command_library`), which that cache and the member
  presentation cache are keyed by.

Async script code:

- Never block the script thread on async code (`.Result`, `.Wait()`, `GetAwaiter().GetResult()`): the
  continuation needs that thread, so the game freezes. On CoreCLR the wait is logged after 3 s
  (`BlockedWaitReportMilliseconds`).
- Awaitables are not pooled: a kept one can be cancelled or awaited again, and token callbacks arrive
  from other threads after the wait ended. Model and rules: [async-scripts.md](async-scripts.md).

Saves and preferences:

- In the web player a save or a preference written as a tab closes is lost, by the user's choice: the
  game hears `OnApplicationPause` and writes, but IndexedDB cannot commit while the page unloads, as in
  other engines' web players. The limit is documented in `Saves`, `Preferences`, `OnApplicationPause`
  and `UNRAVEL.template` (save when the progress changes); a hidden tab keeps its writes. Keeping
  close-time writes would need a synchronous store (localStorage), a design the user has to ask for.

dotnetpp:

- The icall weaver (`deps/dotnetpp/dotnetpp/clrpp/managed/Weaver.cs`, Mono.Cecil) rewrites the dll and
  pdb inside the script build, never at load: a game with prebuilt libraries does not need Cecil. It
  strips the pdb's TypeDefinitionDocuments records, which Cecil's round trip corrupts, and any other
  per-type debug info Cecil reads lazily during Write lands on another type. It reads attribute
  arguments, and an enum argument's type comes from the assembly that declares it, so it takes the
  build's reference folders (`weave_assembly(path, references)`): without them a script with
  `[ShowIf("mode", SomeEngineEnum.Value)]` fails with "Failed to resolve assembly".
- `Clrpp.Managed.dll` and the native bridge check each other's export table at start (`clr_bridge.cpp`,
  "bridge export count mismatch"): a new export redeploys both.

## How it works

- Script thread: `script_system::init` records it (`get_script_thread_id`). Updates run in the frame
  events at `frame_update_priority::scripts` and `scripts_late` (`engine/engine/events.h`);
  `on_frame_begin` sets the managed `Time` before physics runs FixedUpdate and collision callbacks.
  Play hooks: `on_play_begin` -1000, `on_play_end` 1000, `on_pause` 100, `on_resume` -100.
- Domains: the engine library (`engine:` scripts, `Unravel.Core`) and the app library (`app:`
  scripts) load into separate collectible contexts; an app type shadows an engine sample of the same
  name (`append_engine_scriptable_component_types`). `events::on_script_library_loaded` and
  `on_script_library_unloading` are raised for each.
- Editor scripts (every `.cs` under a folder named `Editor` in `app:/data`) build into
  `app-editor-script.dll` against the engine, app and editor libraries. `editor_script_system`
  (`editor/editor/scripting/editor_script_system.h`) loads the editor libraries into domains of their
  own after the engine and app load, lists their commands (`set_command_library`), and on a rebuild of
  one reloads only it: `editing_manager::on_script_recompile` ignores libraries other than engine and
  app, so no checkpoint runs and the undo history stays. A deploy never ships `app-editor-script.*`
  (`is_shipped_compiled_file`, `editor/core/deploy/files.h`).
- Custom editors: the editor's own C# library (`editor_data/data/scripts/`, `Unravel.EditorTools`)
  holds `Editor`, `SerializedObject`, `SerializedProperty` and `EditorGUILayout` (`inspector/`).
  `custom_editor_host` (`editor/editor/scripting/custom_editors.h`) registers the `Editor` types of the
  editor libraries after each load (`set_libraries`), and the Inspector hands a script block to it when
  the type has one (`inspector_entity.cpp`). One managed call per drawn block
  (`EditorHost.internal_n2m_draw`) runs the editor; its widgets are internal calls on
  `Unravel.EditorTools.EditorInternal`, valid only inside that call (`require_draw`), which draw through a
  `custom_editor_sink`. Typed writes and a Button's branch record through `scene_changes_recording`
  (`begin_editor_change`), and the record becomes one undo step when the call returns
  (`finish_editor_change`). Property drawers: the member loop of `inspector_script.cpp` asks the host
  which members a drawer draws (`find_member_drawer`: the row, or each element) and hands their rows
  to `draw_property`, one `EditorHost.internal_n2m_draw_property` call per value inside the script
  block the Inspector opened (`custom_editor_block_scope`). A drawer's call inside an editor's
  (`editor_draw::parent`) adds to the editor's record, and rows it draws again are named from the
  script (`custom_editor_request::path_depth`, `prefab_override_path_cut_scope`), never from the
  value the drawer draws. `SerializedProperty` hands out and stores deep copies of lists and saved
  objects (`PropertyPath.DeepCopy`): a live reference would let an editor change the script outside the
  record.
- Editor windows: `EditorWindow`, `Selection` and `WindowHost` (`inspector/`). `editor_window_host`
  (`editor/editor/scripting/editor_windows.h`) keeps one window per type full name, with its title, its
  open state and its fields as `save_members_to_string` writes them, in
  `project_editor_settings::script_windows`. `WindowHost.internal_n2m_make` makes the object; its
  fields load, then OnEnable runs, each in the scene editor scripts reach (`script_commands::get_scene`).
  `imgui_panels` draws the windows after its panels (`editor_script_system::draw_windows`), each
  `OnGUI` through `custom_editor_host::draw_window`: an `editor_draw` with `window` set and no
  `request`, so the calls that read an inspected script refuse it (`require_inspected_draw`), and
  `DrawFields` draws the window object through the Inspector under `script_member_owner_scope`.
- Agent layouts: `custom_editor_host::record_layout` and `record_window_layout` run an editor or a
  window's `OnGUI` into `layout_sink`, which lists each widget in a `custom_editor_layout`, draws
  nothing and returns every value unchanged. A read is not editable, so `SerializedProperty` writes are
  dropped; a press clicks only the button whose press name (label, then `#2`, `#3`) it names, through
  the same `begin_editor_change` record as a click. An Inspector layout uses an editor slot of its own
  (`make_editor_key` with a mark), so the Inspector's editor keeps its state. A closed window is read
  in an object made for the call (`editor_window_host::record_layout`), and `write_fields` writes into
  such an object first, so a refused value leaves the window as it was. The tools are in
  `editor/editor/system/mcp/mcp_tools_script_editors.cpp`; the editor's own library holds sample
  editors, drawers and windows (`editor_data/data/scripts/samples/`), whose `[MenuItem]`s are listed
  with the project's.
- Build: a `.cs` change calls `set_needs_recompile`; `check_for_recompile` schedules
  `create_compilation_job` on the pool; a successful build raises `events::on_script_recompile`, and the
  editor reloads the domains and the scenes (above).
- Native components reach C# through `native_comp_lut::register_native_component` in
  `bindings/scene_bindings.cpp` and one `register_*_script_bindings()` per area
  (`bindings/script_bindings.h`). Not exposed on purpose: `tag_component` / `layer_component`
  (`Entity.name`, `Entity.tag`, `Entity.layers`), `prefab_component` / `prefab_id_component` (`Prefab`
  assets and `Scene.Instantiate`), `root_component` / `active_component` (active is on `Entity`),
  `script_component` (hosts user `ScriptComponent` subclasses), `test_component`.

## Procedures

- Expose an engine feature, a component or a value type to C#: [add-script-api.md](add-script-api.md).
- Domain unload, `[AutoStaticsCleanup]`, leak reports, bridge files: [domain-unload.md](domain-unload.md).
- Async model, cancellation and the pump: [async-scripts.md](async-scripts.md).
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
- Custom editors, drawers and windows: read them with `inspector_get_layout` and `window_get_layout`,
  click with `inspector_press_button` and `window_press_button`, and take a click back with
  `edit_undo`. Their cost: the Inspector's `Inspector/Script Block` CPU scope
  (`profiler_get_cpu_scopes`) with the entity selected and the Inspector tab in front.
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
| Script library build | `editor/core/asset_compiler/asset_compiler.cpp` (`compile<script_library>`) |
| `dotnet::` API | `deps/dotnetpp/dotnetpp/dotnetpp/dotnetpp/dotnetpp.h` |
| CoreCLR bridge, managed side | `deps/dotnetpp/dotnetpp/clrpp/clrpp/clr_bridge.cpp`, `deps/dotnetpp/dotnetpp/clrpp/managed/` |
