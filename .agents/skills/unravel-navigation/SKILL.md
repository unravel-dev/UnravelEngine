---
name: unravel-navigation
description: >-
  UnravelEngine navigation: Nav Mesh Volumes, tiles and .nav files, the editor's bake service, Nav Areas and cost
  overlays, Nav Obstacles and run-time rebuilds, Nav Links and generated drops and jumps, the crowd (Nav Agents and
  script NavGroups), path queries, additive scenes and large worlds. Use when agents do not walk, paths go wrong,
  tiles are missing or stale, a mesh changes in play, or a horde costs too much.
---

# Navigation

The navigation mesh, its build, the crowd that walks it and the queries that read it:
`engine/engine/navigation/**` (runtime), `editor/editor/navigation/**` (bake service, overlays,
Path Probe, deploy cook), `editor/editor/hub/panels/navigation_panel/**`, the navigation
inspectors in `editor/editor/hub/panels/inspector_panel/inspectors/inspector_navigation.cpp`,
`engine_data/data/scripts/scene/navigation/**` and the `navigation *` suites. The library is
recastnavigation, unmodified, under `deps/3rdparty/recastnavigation`. How an MCP client drives
it: `editor_data/data/mcp/skills/navigation.md` (owned by `unravel-editor-mcp`).

## Gotchas

Mesh and files

- Every volume builds tiles of the project's `tile_size` (16 m) on one world grid. Each tile of
  an agent type has one owner volume: two volumes on one tile is a conflict, not a merge. Tiles
  of different scenes join at a shared border only when each scene's ground runs past it by
  more than the agent's radius.
- A tile builds from physics colliders by default (`geometry` colliders). A convex mesh
  collider is a solid hull, not a surface; a render mesh counts only with `render_meshes` or
  `both`.
- Regions are partitioned by watershed. Monotone or layer partitions keep small obstacles on
  open ground as holes and multiply the polygons; a rebuilt tile must match its bake.
- A bake is `compiled/.navmesh/<key>.nav` in the compiled cache, never in `data/`. The scene
  saves only the key (`set_bake_key`). The bake service writes a file once the volume held
  still for a moment, or at once when the volume leaves the open scene or the editor closes;
  the path is resolved when the bake is made. It keeps the last two files of a volume and the
  saved scene's.
- A `.nav` change bumps `nav_data::FORMAT_VERSION` and keeps the static asserts that tie the
  stored layout to every player's: the file is read on desktop, phone and browser alike.
- A baked tile is built again only when its hash changes, and the hash covers what its sources hold, not how a tile
  reads them. A change that makes another mesh of the same sources mixes a revision into the hash of the sources it
  touches (`NAV_UNEVEN_FOLIAGE_REVISION` in `nav_sources.cpp`), or baked meshes keep the old result.

Play

- `on_play_begin` (`NAV_PLAY_BEGIN_PRIORITY`, after the runner) puts the baked tiles of the
  scenes play starts with in whole, so scripts query the mesh in `OnStart`. Scenes loaded
  additively later stream their tiles in under the frame budget, nearest the views first: a
  script of such a scene finds no mesh in its `OnStart` and waits until `SamplePosition`
  answers.
- The world changes only at the commit point (`frame_update_priority::navigation_sync`, before
  scripts), and once in `on_play_begin`. Queries run on the main thread or inside the frame's
  read scope; from another thread they fail with a sentence.
- A Nav Area that appears or moves in play rebuilds nothing: it is a cost overlay, and a
  polygon takes the overlay's area whole when the shape covers half of it or it holds a fifth
  of the shape. Over large polygons that marks far more ground than the shape. Give a place
  where a cost area appears its own polygons by baking an area that costs 1 under it, one
  other than Walkable (area 0 splits no polygons).
- The baked tiles hold the areas as play found them, and a scene loaded in play with volumes
  of its own brings its areas as they were baked: neither gets an overlay until it moves. The
  scene is told by the area's root (`find_scene_group`). An area saved switched off is left
  out of the bake; switching it on in play makes it an overlay.
- Of the areas, only Not Walkable ones rebuild tiles in play. Tiles are also rebuilt for Nav
  Obstacles, moved or added Nav Links, changed colliders (`runtime_updates` geometry),
  `BuildAsync` and Nav Build Around (`nav_runtime_builder`); areas and obstacles only under
  volumes whose `runtime_updates` is not off. An obstacle is cut out after `still_time` with
  `carve_when_still`; while it moves the crowd steers round it.
- Play's end drops every play-time tile, overlay, agent and group, and puts the baked tiles
  back.

Crowd

- Nav Agents and `NavGroup` members are agents of one crowd (`nav_crowd`), stepped in parallel
  phases after scripts (`frame_update_priority::navigation_crowd`). A command takes effect at
  the next step.
- Agents that follow one target share one search outward from it (a goal field), and a
  follower that walks into the pack round the target stops there: packs settle round the
  target without a surround mode.
- The goal field steps back across links, from where a link lands to where it leaves:
  a polygon's own links name a one-way link only where it starts, so the field finds
  them through the links that land in each tile it reaches (`crowd_field_links`). A
  follower's corridor never ends on a link's polygon: Detour moves over a link only
  with the polygon it lands on.
- A `NavGroup` member has a number; `Add` takes the lowest free one, and `GetPositions` and
  `GetVelocities` write at each member's number, leaving numbers not in use as they were.
  Members have no entities: a script draws them (`Graphics.DrawMeshInstanced`), which skips
  the per-entity costs of models (GI surface cards, shadow casters, transforms).
- Agents farther than `crowd_detail_distance` from every view step every fourth frame.
- A walking agent keeps its corridor until a tile under it changes, or an area overlay makes a
  polygon of it cost more or keeps it off: then it searches again. Straightening the corridor
  keeps to polygons that cost no more than the one the agent stands on, since Detour's ray sees
  only walkable ground and would cut across an area the search went round.
- A link crossed at once (teleport, a completed custom link) lands the agent standing: the
  jump of that step is no speed to carry on with.
- `moved_by` decides who moves the entity: the agent, its Character Controller, or a script
  reading `desiredVelocity`. Two movers on one entity fight. With `agent`, an entity moved by
  anything else (even 1 mm) is a teleport: the agent warps there, which drops a link it is on.
  A crossing's animation moves a child, never the agent's own entity.

Links

- A Nav Link belongs to the tile its start lies in; its end lands in that tile or a neighbour.
  Turning it on or off patches flags in place; moving or adding one in play rebuilds its start
  tile.
- Generated links (`generate_links`, `max_drop`, `max_jump`) are one-way drops and same-height
  jumps made as a tile builds; `nav_get_tile` lists each candidate with the reason it was not
  made.
- An agent takes a link within 1.5 radii of its start (`starts_link`): its status is `on_link`
  and its link's phase `approaching` while it slides to the start, `waiting` at a Custom link,
  then `crossing`, with `progress` from 0 to 1 over `duration` (a jump or drop at least 0.35 s,
  a climb at half speed, a teleport and a custom link 0). Scripts time a crossing's animation
  from the phase and progress (`linkPhase`, `linkProgress`, `NavGroup.GetLinkStates`).
- `link_ahead` names the next link only while the corners (`crowd_max_corners`, 4) reach it:
  `findCorners` ends at the first link, so one past more turns than that is not seen yet.

## How it works

```text
editor: nav_bake_service plans each volume of the open scene (nav_volume_build), queues tiles
        -> nav_build_scheduler (workers) -> nav_tile_builder (Recast) -> nav_world.on_tile_built
        -> assemble .nav, publish to nav_system, set the volume's key, write the file
runtime: nav_system::on_frame_update (commit point) -> sync_volumes (baked tiles by key,
        budgeted) -> sync_area_overlays -> sync_links -> nav_runtime_builder (obstacles,
        blocking areas, links, BuildAsync, Nav Build Around) -> nav_world::sync
        nav_agent_system -> nav_crowd::step (after scripts)
queries: nav_query (paths, islands, raycasts) with nav_poly_index tables (islands, overlays),
         long paths over per-tile graphs (nav_tile_graph.h, nav_tile_route.cpp)
deploy: nav_cook builds a stale volume whose sources load, reports one never built, and
         ships the .nav files of the scenes it ships
```

## Procedures

- A volume shows no mesh in play: `nav_get_status` (state, key, problems); look for the key's
  file under `compiled/.navmesh/`; a scene saved with a key whose file is missing has no mesh
  until it is opened and built again in the editor.
- A path goes wrong: `nav_find_path` with `show`, then `nav_sample_points` on its ends (area,
  island, polygon); `nav_get_islands` for a gap; `nav_get_tile` with `show_stage` for a tile
  that lost ground.
- An area does not cost in play: sample a point inside it while it is active. The area the
  sample reports is the mesh's area after overlays.
- A horde is slow: `profiler_get_cpu_scopes` with the prefixes `Navigation/` and `Script/`;
  compare entities against instanced draws before tuning the crowd.
- Changing the `.nav` layout: bump `FORMAT_VERSION`, update the asserts, add a case to the
  "navigation format" suite.

## Verify

- Build `editor` and `tests` in both trees; run the suites "navigation format", "navigation
  build", "navigation query", "navigation runtime", "navigation crowd" and "navigation links",
  one `--suite` each. The query suite's check count varies between runs (one per frame of its
  frame loop); its failures do not.
- In an editor of your own (`unravel-editor-mcp`): `editor_wait_for {"navigation_ready":true}`,
  save, play, and read `nav_get_status` (its `runtime` field) and `nav_get_agents`.
- The Navigation sample (`UnravelEngine-Sample-Navigation`) proves the features station by
  station; its Crypt station runs 500 monsters in three modes and shows their costs.

## Entry points

| File | What it holds |
|------|---------------|
| `engine/engine/navigation/nav_world.h` | tiles, cost overlays, path requests, the commit point |
| `engine/engine/navigation/nav_query.h` | paths, islands, raycasts, polygon index tables |
| `engine/engine/navigation/ecs/systems/nav_system.h` | sync of volumes, overlays, links, the runtime builder |
| `engine/engine/navigation/nav_crowd.h` | the crowd: agents, groups, shared searches, avoidance |
| `engine/engine/navigation/nav_tile_builder.h` | one tile from sources to Detour data |
| `engine/engine/navigation/nav_runtime_builder.h` | rebuilds in play |
| `engine/engine/navigation/nav_data.h` | the .nav file and its version |
| `engine/engine/navigation/nav_volume_build.h` | volumes, plans, area marks |
| `editor/editor/navigation/nav_bake_service.h` | editor builds and file writes |
| `editor/editor/navigation/nav_cook.h` | what a deploy builds and ships |
| `engine_data/data/scripts/scene/navigation/Navigation.cs` | the C# queries |
