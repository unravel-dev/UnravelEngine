---
name: unravel-architect
description: >-
  Design checklist for UnravelEngine changes that cross areas: a new subsystem or system,
  a public C++ or C# API, a file or serialization format change, a feature spanning engine,
  editor, assets and scripts, or a new CMake target. Use before implementing such a change,
  to name its contracts, touch points, play-mode boundary, migration and commit order.
---

# Cross-area design

A read-only checklist for a change that reaches more than one area or adds a contract other
code will depend on. Each area's procedures stay in its skill (catalog:
`.agents/skills/README.md`); the per-change checks for components, fields and formats are in
AGENTS.md ("Changing a shared contract").

## Gotchas

- Services live in `rtti::context` (`ctx.add<T>()`, `ctx.get<T>()`,
  `engine/core/context/context.hpp`); a new global or singleton beside it is a second source
  of truth.
- Frame-event order and service creation order are contracts: `unravel-ecs-component`, "Frame order
  and systems".
- Rendering goes through `engine/core/graphics/`; bgfx changes only as patches
  (`deps/AGENTS.md`).
- A per-object variation reuses the object the engine already has (a material instance of a
  material), never a side channel or a new value type next to it (`unravel-materials`); a
  script API exposes those same objects (`unravel-scripting`).
- A feature has one system, used for the simple case and the advanced one alike. A better
  approach replaces the old one and upgrades old scenes, prefabs and assets on load; it never
  ships beside it.
- An improvement that suits every asset goes into the standard path. A setting names what it does
  (Preserve Area), never the use it was made for (no "Foliage LODs" mode); a use case turns it on.
- A format change keeps old files loading (a version or a backward-compatible LOAD) and keeps
  asset uids and prefab override paths (`serialization_path` in
  `editor/editor/hub/panels/inspector_panel/inspectors/inspectors.h`) stable.
- A new library, a new CI trigger or a relaxed version check is the user's decision; a design
  names it as a question.

## How it works

Layers, each depending only on the ones before it: `deps/`, `engine/core/`, `engine/engine/`, then
`game/` (the player) on one side and `editor/core/`, `editor/editor/` on the other.

The surfaces a feature can have, and the skill that owns each:

| Surface | What it holds | Owner |
|---------|---------------|-------|
| Runtime API | types in the context, events, systems | `unravel-ecs-component` |
| Persistence | ser20 SAVE/LOAD, meta under `engine/engine/meta/` | `unravel-ecs-component`, `unravel-prefabs` |
| Editor | inspectors, panels, undo, gizmos | `unravel-editor-panel` |
| MCP | tools that call the editor's own functions | `unravel-editor-mcp` |
| Scripts | C# under `engine_data/data/scripts/`, bindings under `engine/engine/scripting/` | `unravel-scripting` |
| Assets | importer, `.meta`, compiled output, loading | `unravel-assets` |
| Rendering | passes, shaders, pipeline steps | `unravel-rendering`, `unravel-materials` |
| Build and data | targets, data copies, suites | `unravel-build-verify` |

## Procedures

1. Write the contract before code: each surface above that the change touches, with its
   types, events, formats and owner.
2. Answer the play-mode boundary: what runs in edit mode only, in play only, what resets when
   play ends, what survives it (`unravel-ecs-component`, play-mode.md).
3. List the touch points per owning skill and run the shared-contract checks of AGENTS.md.
4. Plan the migration of existing projects and samples.
5. Order the commits by dependency - library, engine core, engine systems, editor, data and
   scripts - each one building and passing its suites on its own.
6. Name the verification of each step (`unravel-build-verify`).

## Verify

- [ ] No public API beyond what the feature needs.
- [ ] Which frame pays for slow work is stated.
- [ ] Each commit builds in Debug and RelWithDebInfo and passes its suites.
