# Unravel game project - agent instructions

Always-on rules for AI coding agents working in this project. The editor rewrites this file
each time it opens the project, so this project's own rules belong in `AGENTS.md`.

## Layout

- `app:/` is this project root. Source content and scripts live under `app:/data/`.
- Asset keys look like `app:/data/Foo/Bar.ext` - never use OS absolute paths for assets.
- Put all game `.cs` scripts under `data/` (any subfolder). Scripts outside `data/` are not compiled.
- Do **not** edit `compiled/`, or change `.meta` UIDs, unless the user explicitly asks.
- A new project may have no saved scene yet; scenes persist as `.spfb` under `data/` after save.

## Editor MCP tools

- While the Unravel editor runs it serves MCP tools for scenes, entities, components, assets,
  materials, scripts, play mode and viewport captures. Its MCP panel shows how to connect.
- With the tools connected, call `skills_list` before any non-trivial task and fetch the
  relevant guides with `skills_get`, starting with `getting-started`. They match the running
  engine and give the correct tool order.
- Search the engine's C# API with `scripts_api_search` and `scripts_api_get`.
- Mutating tools refuse play mode: stop it with `play_set_active` before editing. Transforms, component
  properties and active state can be changed while playing; the change is temporary and gone when play stops.
- Without the tools, scripts and UI files can still be edited as text. Everything under
  Assets below waits for the editor.

## Engine API

- Engine script sources live in the parent `data` folder of the `engine-script.dll`
  referenced by the project's `.csproj`. Read those before inventing helpers.
- Use any public function and class defined there.
- Prefer provided engine utilities: math (`Vector2`/`Vector3`/`Quaternion`/`Mathf`/...),
  `Random`, `Physics`, `Input`, `Assets`, `Scene`, components, UI, gizmos, logging, etc.

## Scripts

- Inherit `ScriptComponent`.
- Lifecycle: `OnCreate` -> `OnEnable` -> `OnStart` (play mode) -> `OnUpdate` /
  `OnFixedUpdate` / `OnLateUpdate` -> `OnDisable` / `OnDestroy`.
- Editor hooks, in edit mode too: `OnValidate` runs after the editor sets a script's values
  (clamp and derive there, flag a wrong value with `WarnField(nameof(field), "Message.")`);
  `OnDrawGizmos` / `OnDrawGizmosSelected` draw with `Gizmos`.
- Inspector rows follow attributes of `Unravel.Core`: `[Header]`, `[Space]`, `[Tooltip]`,
  `[Label]`, `[Range]`, `[TextArea]`, `[ColorUsage]`, `[ReadOnly]`, `[Delayed]`, `[ShowIf]` /
  `[HideIf]` / `[EnableIf]` / `[DisableIf]` (by another member's value), `[HelpBox]`,
  `[ContextMenuItem]` (a method in the row's menu) and `[Order]`.
- Load assets with `Assets.GetAsset<T>("app:/data/...")` (or by `Guid`), not a Unity-style Load API.
  It returns at once; what the asset uses loads where it is first used. To load a large prefab or a
  level's assets without a stall there, `var load = Assets.GetAssetAsync<T>(...)`, then
  `await load.WaitAsync(destroyCancellationToken)` and use `load.asset`. Load once and keep the asset.
- Prefabs: `Scene.Instantiate("app:/data/....pfb")`. Scenes: `Scene.LoadScene(...)`, or
  `Scene.LoadSceneAsync(...)` to load one in the background.
- Hot-reload: avoid static caches of `Type`, delegates, or script instances across recompile;
  use `[AutoStaticsCleanup]` when statics must be cleared.

## Entities

- `Entity` is a **struct** and cannot be compared to `null`.
- Use `entity.IsValid()`, or the bool conversion: `if (entity)` / `if (!entity)`.

## Assets

- Do **not** write asset files by hand (scenes, prefabs, materials, `.meta`, compiled
  assets): create and change them through the editor - its MCP tools or the Content
  Browser - which run the real setters and keep ids and sidecars right.
- Import through the editor (MCP `assets_import_batch` or the Content Browser) rather
  than hand-copying files into the project without sidecars.

## Working style

- Gameplay hooks (`OnStart` / `OnUpdate`) run in play mode; do not assume edit-time
  mutations apply while playing.
- A scene task done twice becomes an editor command: `[ContextMenu("Label")]` on a script's public
  method without parameters, or `[MenuItem("Tools/Label")]` on a public static method taking nothing
  or `Entity[] selection`. The editor's menus and the `scripts_run_command` MCP tool run it, and in
  edit mode each run is one undo step.
- Scripts under a folder named `Editor` (any depth of `data/`) are editor scripts: the editor loads
  them and a deployed game never ships them. They may use the game's types; the game's scripts cannot
  use theirs. Put tools only the editor needs there.
- A custom Inspector block is an editor script class derived from `Editor` with
  `[CustomEditor(typeof(T))]` (`using Unravel.EditorTools;`): it finds values with
  `serializedObject.FindProperty("member")`, draws with `EditorGUILayout` and writes through the
  properties (`range.floatValue = ...`), so edits undo, record prefab overrides and run `OnValidate`.
- A property drawer is an editor script class derived from `PropertyDrawer` with
  `[CustomPropertyDrawer(typeof(T))]`, `T` a serializable type or a `PropertyAttribute`: its
  `OnGUI(property, label)` draws every such value's row, list elements included, and writes through
  `property` as a custom editor does.
- A tool panel is an editor script class derived from `EditorWindow`, opened by a static
  `[MenuItem("Windows/...")]` method that calls `GetWindow<T>("Title")`: its `OnGUI` draws with
  `EditorGUILayout`, `DrawFields()` draws its own fields, `Selection.entities` lists the selected
  entities, and the project keeps its public fields across play, reloads and restarts.
- Keep a game's settings in `Preferences` (`SetFloat("volume", v)`) and a player's progress in
  `Saves` (`await Saves.WriteAsync("slot1", progress)`, `ReadAsync<Progress>`), a data class of
  the game's own with `[SaveVersion(n)]` and `ISaveUpgrade` for changes; not in files of the
  game's own. A renamed member keeps its saved value with `[FormerName("old")]`. In the browser
  a save made as the tab closes is lost: write saves when the progress changes and call
  `Preferences.Save()` after a settings change, not only in `OnApplicationPause`.

## RCSS / RmlUi

- Do not use the `solid` keyword.
- Only use RmlUi-supported properties:
  - https://mikke89.github.io/RmlUiDoc/pages/rcss/property_index.html
  - https://mikke89.github.io/RmlUiDoc/pages/rcss/font_effects.html
  - https://mikke89.github.io/RmlUiDoc/pages/rcss/filters.html
- Color alpha is **0-255**, not 0-1.
- In `.rcss` files measure in **`dp`**, never `px`. A `dp` is the same apparent size on every screen, like a CSS pixel, so `16dp` is readable on a desktop and on a phone. A phone has less room (about 850 x 380 dp held sideways): answer it with `@media (max-height: 500dp)` and `(max-width: 600dp)`, and never scale from a script. The recipe is in the MCP skill `ui`, section "Fitting every screen".
