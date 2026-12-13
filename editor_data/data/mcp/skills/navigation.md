---
name: navigation
title: Navigation - volumes, areas, the mesh and the agents that walk it
description: How walkable ground is made - Nav Mesh Volumes, Nav Areas, the project's agent types and areas - how the editor keeps it built, how to wait for it and read its state, how to query paths, points, reachability, islands and tiles, how Nav Agents and script groups walk it in play and how to read them, how to show it in a capture, what scripts call, and what a deploy ships. Read before placing volumes, adding agents or checking that agents can walk somewhere.
order: 78
---
# Navigation

Agents walk on a navigation mesh. A **Nav Mesh Volume** marks where the mesh is
built; a **Nav Area** marks ground as an area (water, road) or leaves it out.
The editor keeps every volume of the main scene built as the scene changes, a
few tiles at a time on worker threads.

## Project settings

- settings_get {"group":"navigation"} lists agent_types, areas, tile_size,
  single_thread_budget_ms, path_search_budget, crowd_detail_distance and
  crowd_path_searches.
- agent_types: one entry per size of walker (name, radius, height,
  step_height, max_slope). Each builds a mesh of its own; the first is the
  default. A type's name finds its tiles in a built file, so renaming one
  builds it again. generate_links (off by default) makes one-way drops off
  ledges no higher than max_drop (metres, default 2) and jumps over gaps no
  wider than max_jump (metres, default 1.5), at the same height, as the
  tiles build.
- areas: Walkable, Not Walkable and Jump are built in and keep their places;
  the project's own follow them (name, cost, color). Cost multiplies the
  length of a path across the area. Each tile's graph (below) is costed by
  them, so changing a cost builds every volume again.
- tile_size (metres, default 16): changing it builds every volume again.
- path_search_budget (polygons, default 4096; 2048 on phone and web): the
  most polygons one path search looks at. A search that runs out goes on
  over the tiles' graphs; only when that fails too it returns a partial
  path and says so.
- Long paths: every tile keeps a graph of the ways across it, made as it
  builds. From 8 tiles apart, a path search first finds the tiles to cross
  over the graphs, then the way inside them a few tiles at a time, each
  leg within the budget; nearer, the plain search runs first. nav_find_path
  reports the polygons looked at either way.
- crowd_detail_distance (metres, default 40; 25 on phone and web): agents
  farther than this from every camera step every fourth frame. 0 steps
  every agent every frame.
- crowd_path_searches (default 32; 16 on phone and web): the most path
  searches the crowd starts in one frame; the rest wait (status waiting).

## Make a volume

1. scene_create_batch {"items":[{"kind":"nav_mesh_volume"}]} makes a volume
   fitted to the scene's geometry in whole tiles, and selects it.
2. nav_fit_volume {"entity_id":...} fits an existing one again after the
   level grows (one undo step).
3. Component fields (scene_set_component_properties_batch, component Nav Mesh
   Volume): size, agent_types (bits), geometry (colliders, render_meshes,
   both), include_layers, bake (ahead_of_time, in_game), runtime_updates (off,
   obstacles, geometry) and detail (coarse, standard, fine).
   - colliders is the default and the cheapest: the ground agents stand on
     is what the physics stands on.
   - runtime_updates keeps a voxel cache per tile so tiles rebuild in play;
     off saves the memory when nothing changes the ground in play.
     obstacles rebuilds the tiles under Nav Obstacles that stand still and
     Not Walkable Mark Volume areas that appear or move; geometry also reads
     the volume's colliders twice a second and rebuilds the tiles whose
     static colliders changed.
   - bake in_game ships no file: the volume has no mesh until a script
     calls await Navigation.BuildAsync(token), which builds every in_game
     volume from what the scene holds then, nearest the cameras first.
   - For a world too large to build whole, add a Nav Build Around component
     (build_radius and drop_radius, in metres) to the player or the
     camera. While the game plays, in_game volumes keep the
     tiles within build_radius of one built, without BuildAsync, and drop
     those farther than drop_radius from all of them; BuildAsync then builds
     only those tiles. Keep drop_radius wider than build_radius, or a tile
     at the edge builds and drops as the entity steps back and forth.
4. The scenes play starts with have all their baked tiles when play begins,
   in the editor and in a deployed game alike: scripts can query the mesh in
   OnStart. Scenes loaded additively later bring their volumes with them:
   their baked tiles go in a few a frame, nearest the cameras first, and go
   at once when the scene unloads. Tiles of two scenes stitch at their shared border when
   each scene's ground runs past that border by more than the agent's
   radius.
5. Two volumes of one scene must not cover the same tiles for the same agent
   type: each tile has one owner. nav_get_status names the conflict.

## Areas

Nav Area component: mode mark_geometry (the entity's own colliders or meshes
become the area), mark_volume (a box or cylinder of size marks the ground
inside it) or leave_out (its geometry is not walkable at all); area picks the
area; agent_types limits which meshes it changes. A mark_volume that appears
or moves in play rebuilds nothing: a polygon takes its area whole when the
shape covers half of it or it holds a fifth of the shape, until play ends or
the shape moves back; agents whose way crosses those polygons search again
and go round when it costs more. A Not Walkable mark_volume also rebuilds
the tiles under it without its ground when the volume's runtime_updates is
not off.

- The baked tiles hold the areas as play found them, and a scene loaded
  additively in play with volumes of its own brings its areas as they were
  baked: neither changes anything until it moves.
- An area saved switched off (scene_set_active_batch) is left out of the
  bake; switching it on in play makes it take its polygons. For ground that
  catches fire in turn, save the fire's areas switched off and switch them
  on from a script.
- Over a large polygon such a shape marks far more ground than itself. Give
  the place its own polygons: bake a mark_volume of an area that costs 1
  (other than Walkable) under it, and the shape takes only those.

## Obstacles

Nav Obstacle component, for what moves in play and blocks agents (a door, a
cart): shape from_collider (the colliders of the entity and its children,
any body type),
box or cylinder (center and size, scaled by the entity), carve_when_still
and still_time (seconds). While it moves, agents steer round it. Once it
has stood still for still_time, the tiles under it rebuild without it on
the worker threads (about a millisecond each) and paths go round it; when
it moves again they rebuild back. Its entity and children are left out of
every bake. The Inspector says, while the game plays, whether it is cut
out or steered round; NavObstacleComponent.isCarved says the same to C#.

## Links

Nav Link component, for what walking does not join: a gap, a ledge, a
ladder, a door, a teleporter. start and end are in the entity's space;
width (metres, 0 joins two points) spreads it along an edge; two_way;
traversal walk, jump (an arc), drop (off the edge, then a fall), climb (at
half speed), teleport (at once) or custom; area (the cost of crossing it,
Jump by default); enabled. The tile its start lies in adds it when it
builds, and its end lands in that tile or a neighbour. An end joins the
mesh within the agent type's radius across and its step up or down; the
Inspector says when an end is farther. enabled off and on changes the mesh
in place, with no build. Moving a link or adding one in play rebuilds its
start tile when the volume's runtime_updates is on. A one-way link joins
two islands one way: nav_check_reachable and paths follow it, back is not
reachable.

Generated links: nav_get_tile reports links and generated_links, and
link_candidates lists each drop and jump the build tried, the rejected
first, with its reason ("The landing is 2.4 m below. Max Drop is 2.0 m.").
The Path Probe's Links mode does the same in the Scene view: a click opens
the tile's candidates (red ones rejected, the hovered one explained), and a
second click adds a Nav Link as one undo step.

While an agent crosses a link its status is on_link. At a custom link it
waits at the start until its script calls CompleteLink. Its link's phase
is approaching (it slides to the start), waiting (custom only) or crossing,
with progress from 0 to 1 over duration seconds.

## Wait, then read

- After an edit: editor_wait_for {"navigation_ready":true}. It is met once a
  check of the volumes that began after the call finds nothing building or
  waiting for assets.
- While the game plays, nav_get_status's runtime field counts obstacles
  cut out and steered round, tiles building and rebuilt (with the last
  rebuild's time), the last game build's tiles and time, the last read
  of the colliders for geometry volumes, and around_entities, around_tiles
  and around_check_ms for Nav Build Around.
- nav_get_status: per volume its state (Ready, Building, Out of Date, Failed,
  Waiting, Cleared, Built in Game, Empty), tiles, polygons, memory
  (mesh_bytes, graph_bytes for long paths, cache_bytes), the agent
  types it builds for and its problems.
- nav_build builds a volume that was cleared or failed, or every volume when
  the Navigation window's Rebuild Automatically is off. With it on (the
  default) the volumes already follow every edit.
- The volume keeps its build's key: save the scene (scene_save) so the game
  finds the build. The file is written a moment after the build, or at once
  when the scene closes; it lies in the compiled cache at
  .navmesh/<key>.nav. A deploy builds a volume whose key is out of date and says
  so in the log; audit_run reports it as navigation.stale.

## Ask the mesh

These work in edit mode and in play, and answer what a script's Navigation
calls answer. Each takes agent_type by name (the overlay's when left out),
exclude_areas (area names never walked) and area_costs ({"Water":5}).

- nav_find_path {"from":[x,y,z],"to":[x,y,z]}: status complete, partial or
  failed; a partial or failed path says why in reason (target on another
  island, an area kept off, the search budget, a point off the mesh). Its
  corners, length, cost, polygons walked and looked at, and milliseconds.
  "show":true draws it in the Scene view through the Path Probe.
- nav_sample_points {"points":[[x,y,z],...]}: per point whether a mesh lies
  within max_distance (2 m), the point on it, its area, island, tile,
  polygon and the volume that built it.
- nav_check_reachable {"from":...,"to":...}: reachable, and reason when not.
  Points on different islands answer without a search.
- nav_get_islands: the parts nothing walkable connects, the largest first,
  with a point on each. More than one island is often a roof, a ledge or a
  gap too narrow for the agent type. "show":true colours them in the view.
- nav_get_tile {"point":[x,y,z]} or {"tile":[x,z]}: the tile's polygons and
  bytes, the volume planning it, a build of it with each stage's count and
  milliseconds, and its sources by triangles. Use it for a slow, empty or
  holed tile. "show_stage":"voxels" (regions, contours, polygons, detail)
  draws that stage over the tile in the Scene view.

The Navigation window's Path Probe does the same by hand: Path (click the
start, then the end), Reach (what a point can walk to; the rest dims) and
Inspect (hover a polygon, click to open its tile's stages).

## Agents

A **Nav Agent** component walks its entity on the mesh while the game plays;
in edit mode it does nothing. Fields (component Nav Agent): agent_type,
radius, speed, acceleration, turn_speed, stop_distance, moved_by, avoidance,
priority (low, normal, high, highest) and can_be_pushed.

- moved_by agent (default): the agent places the entity on the mesh and
  turns it. character_controller: the agent hands its velocity to the
  entity's Character Controller, which moves it with collisions and gravity,
  and follows where it went. script: nothing moves the entity; a script
  reads desiredVelocity and nextCorner and moves it.
- radius keeps other agents away and keeps walls at the agent type's radius
  plus whatever radius it has beyond the type's: an agent wider than its type
  fits only through gaps the type's mesh leaves wide enough.
- Agents steer around each other (avoidance); one with a higher priority
  keeps its line and one standing still steps aside. Agents meeting head on
  pass on the right.
- Many agents that follow one target share one search, and a follower that
  walks into the pack around the target stops there: the pack settles round
  the target, the late ones walking around its edge to the far side. The
  shared search takes links as one agent's search does.
- An agent that makes almost no progress for 3 seconds is stuck and says
  why in its reason; one more than its radius off the mesh is off_mesh. When
  play ends every agent and group is dropped.
- A disabled entity's agent leaves the crowd and joins again when enabled.

Read them in play: nav_get_agents lists the crowd's counts by status, its
groups and its last step (agents stepped, searches, milliseconds), then each
Nav Agent with its status, position, velocity, destination, distance left,
path status, reason, link (traversal, phase, progress, duration, ends; null
off a link) and link_ahead (the next link among its next corners and the
distance to its start; null when none). {"status":"stuck"} lists the stuck
ones; {"entity_id":...} reads one agent with its next corners, desired
velocity and the agents it steered around. Use play_skip_frame between reads
to watch an agent walk.

## See it

- viewport_set_overlays {"navigation":true} draws the mesh of every volume in
  its areas' colours in the Scene panel, and {"nav_volumes":true} the boxes
  and tile grids of the selected volumes and the boxes of the selected Nav
  Areas (selection_set picks them).
  {"navigation_agent_type":"<name>"} picks whose mesh is drawn, and
  {"navigation_colors":"islands"} colours it by island.
- While the game plays, {"nav_agents":true} draws every agent and group
  member as a ring in its status's colour, and {"nav_agent_details":true}
  the selected Nav Agents' next corners, velocities and the agents they
  steer around. viewport_capture_game includes them.
- viewport_capture_scene then shows it. Look for gaps at doorways (an agent
  type wider than the gap), steps the mesh does not climb (step_height) and
  slopes left out (max_slope).

## Scripts

C# reaches the same queries through the static Navigation class:
SamplePosition, FindPath (into a reused NavPath, or FindPathAsync answered
at the next frame), Raycast, IsReachable, RandomPoint and FindNearestEdge.
A NavFilter picks the agent type by name, keeps areas off and sets costs.
Queries run on the main thread: from a worker thread the call throws, as
every engine call does. FindPathAsync is the way to keep a long search off
the script's frame.

A Nav Agent's component (NavAgentComponent) answers SetDestination(point)
(false when no mesh is near it), Follow(entity, stopDistance), Stop(),
Warp(point), Push(displacement) and await MoveToAsync(point, token), which
ends Arrived, ReachedNearest (no path leads all the way), Failed, Stuck or
Stopped (another command took the walk); cancelling the token stops the
agent and throws OperationCanceledException. It reads status, pathStatus,
reason, remainingDistance, velocity, desiredVelocity and nextCorner. On a
link (status OnLink) it reads linkTraversal, linkStart, linkEnd, link (the
NavLinkComponent's entity), linkPhase (Approaching, Waiting, Crossing),
linkProgress (0 to 1) and linkDuration (seconds): a jump clip starts as the
phase turns Crossing. linkAhead names the next link while it still walks
(traversal, ends, distance, link). At a Custom link isWaitingAtLink is true
until the script plays the crossing and calls CompleteLink(). With movedBy
Agent, a script that moves the agent's own entity warps it off the link:
animate a child. NavLinkComponent sets start, end, width, twoWay, traversal,
area and enabled from C#. NavBuildAroundComponent sets buildRadius and
dropRadius. A NavGroup holds agents without entities for a pack or a horde:
new NavGroup("Small", capacity: 2000), Add(position) returns a member number
(the lowest free), then Follow, SetDestination, Push, Remove and
GetPositions(span) / GetVelocities(span) / GetLinkStates(span), which write
at each member's number; CompleteLink(member) ends a member's Custom link.
Draw them with Graphics.DrawMeshInstanced each frame: no entities means none
of their models' costs (GI cards, shadow casters, transforms). Dispose drops
the group.

## Deploy and audit

- A deploy ships the built file of every Ahead of Time volume of the scenes it
  ships, and only those. A volume never built ships no navigation, and the
  deploy log says which.
- Project audit rules (audit_run): navigation.stale (saved build out of date),
  navigation.volume_overlap (two volumes on one tile), navigation.memory
  (mesh and voxel cache over the platform's limit: 256 MiB desktop, 32 MiB
  phone, 48 MiB browser) and navigation.runtime_geometry (runtime_updates
  geometry over more tiles than 1024 desktop, 256 phone and browser) and
  navigation.agent_without_mesh (a Nav Agent whose agent type no volume of
  its scene builds).
