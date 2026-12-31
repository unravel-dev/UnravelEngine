---
name: verification
title: Verifying scenes - captures, play mode, logs, profiling, project audit
description: Scene viewport captures and framing helpers, debug views, the play-mode capture choreography for physics/animation/particles, frame stepping, log tailing, per-pass GPU profiling and the project audit.
order: 70
---
# Verifying scenes: captures, play mode, logs, profiling

## Scene viewport captures (edit mode)

- viewport_set_camera poses the Scene panel camera: position plus
  rotation_euler (yaw 0 faces +Z, yaw 180 faces -Z, positive pitch looks down)
  or target, a world point to look at. It stops camera motion first, so the
  pose holds. viewport_get_camera reads the current pose.
- viewport_capture_scene captures a frame rendered after the call (scale 0.5
  is enough to judge composition); settle_frames lets temporal effects settle
  after a big change. A hidden Scene tab renders for the capture.
- Framing without math: viewport_focus {entity_ids} (or center + radius, or
  min + max) frames like the editor's F key, keeping the camera's view
  direction - aim first (viewport_set_camera with target) when the side
  matters. duration 0 is instant, which a capture or viewport_get_camera right
  after it needs; viewport_orbit_camera orbits a pivot by yaw / pitch;
  viewport_reset_camera restores the default pose.
- Scene captures include the editor's gizmos, icons and grid, which can read as
  geometry (a light's or a camera's icon as a glowing sphere or a lit wall).
  viewport_set_overlays {"gizmos":false,"grid":false} hides them until set back
  (nothing is saved); viewport_capture_game shows the game camera's view
  without them, which is what the game will look like.
- viewport_set_culling {"camera":"game"} culls the Scene view for the game camera
  while the Scene camera looks from anywhere: what the game camera culls is
  missing from viewport_capture_scene, and that camera's view is outlined in
  orange. Set it back to "own" afterwards.
- viewport_set_debug_view switches visualization ("full", "base_color",
  "normals", "depth", "velocity", ...). Always restore "full" afterwards.
  viewport_list_debug_views lists every mode grouped, with what it shows and
  what its colors mean - call it instead of guessing a name.
  "particle_overdraw" shows how many particle layers each pixel shades (blue 1,
  green 4, yellow 8, red 16, white 32+): the view to judge an effect's fill
  cost before reaching for half_resolution, octagon or max_screen_size.
  "surface_overdraw" shows in the same colors how often the G-buffer shaded each
  pixel, and "surface_layers" how many surfaces were drawn there, hidden ones
  included: high layers over low overdraw is geometry that culling could skip.
  Models drawn from clusters flicker in "surface_overdraw" alone, because the
  GPU orders their clusters anew each frame: compare frames in the other views.
  "cluster_levels", "clusters" and "cluster_triangles" show the models drawn
  from clusters over the darkened image, while graphics.cluster_rendering is
  on; "scale" multiplies the error left in them. A mesh is drawn from its
  levels of detail until its clusters are built (stats_get, scene_view.clusters,
  opening_meshes). These views also print the counts of that frame at the
  bottom left. scene_view.shadow_clusters counts the clusters that the shadow
  maps rendered that frame drew.
- viewport_set_path_tracer {"enabled":true} shows a path traced reference of
  the Scene view in place of the rendered image, to compare lighting against.
  It gains samples every frame while the camera and the scene hold still and
  starts over when either changes; call it without arguments to read the
  samples per pixel, and capture once they are high enough for the noise to
  settle. {"enabled":false} shows the rendered image again. A scene too large
  for the GPU is traced with less detail: when simplified_submeshes or
  left_out_submeshes is not 0, the image is no full reference. The submeshes
  whose loss shows least from the camera give way first, so moving closer
  brings a submesh's detail back.

## Play mode testing (physics, animation, particles, scripts)

Most scene-editing tools refuse play mode, so choreograph (the Scene panel still renders
during play - viewport_set_camera {target} and viewport_capture_scene film a
paused moment from any angle). scene_set_transforms_batch,
scene_set_component_properties_batch and scene_set_active_batch do work while
playing: they change the running game (temporary: true in the result) and the
change is gone when play stops - to nudge an object mid-test or tune a value
live, not to build the scene.

1. Move the game's Main Camera entity (scene_set_transforms_batch, WORLD pose)
   to frame the target - BEFORE entering play.
2. play_set_active {"active":true}; editor_wait_for {"play_phase":"running"}
   returns once the simulation runs - capture after that.
3. viewport_capture_game (it renders the game view itself, even with the Game
   tab hidden). width + height (e.g. 1280 x 720) capture at that resolution
   and restore the previous size afterwards; viewport_set_render_size
   {"panel":"game",...} keeps the game at one size (0 x 0 to undo). With a
   phone or tablet preset in the Game panel the game behaves as that device
   (touch controls, safe area) at any capture size; pick a desktop preset for
   desktop captures.
4. play_set_active {"active":false} - edit state is restored, including
   everything physics moved. The scenes reload after a stop: wait for
   editor_wait_for {"play_phase":"inactive"} before the next edit or play
   toggle, and decide whether play runs from editor_get_status, not from an
   error you caught.
5. play_set_time_scale {"time_scale":0.25} slows game time (up to 10 speeds it
   up; 0 stops it while frames go on); play stopping puts it back to 1.
   editor_set_frame_pacing sets vsync and the frame cap for the session.
6. editor_get_status answers "am I in play?" when unsure; play_set_paused +
   play_skip_frame give deterministic frame stepping: each step runs scripts,
   physics and animation once over 1/60 s, so a capture after every step
   films script-driven motion frame by frame. play_skip_frame {"count":30}
   steps 30 frames in one call and returns once they ran.
7. scripts_invoke calls a public method of a running script with arguments
   (a spell's TryCast at [x,y,z], a door's Open()) - repeatable where clicks
   and key presses depend on timing and screen position. Paused, then
   play_skip_frame, it freezes the result at an exact frame.
8. particles_control_batch plays, stops or emits an emitter (edit or play
   mode) and reports num_particles and simulated: an emitter showing nothing
   with simulated false is frozen by renderer-based culling (no camera saw it).
9. Animation: animation_set_parameters {"entity_id", "triggers":["Attack"]} fires
   a controller move without input timing; paused, a capture after every
   play_skip_frame {"count":4} makes a frame strip of the move. Root motion
   is proven by the entity's position before and after; a bone that drifts
   away from its entity and slides back afterwards means motion stayed in the
   pose. IK and other rig modifiers only show in captures (see components).

10. Scripts that draw with `Gizmos` (aims, ranges, paths, labels with a state)
   show those shapes in game captures while the Game panel's Gizmos toggle is
   on (viewport_set_overlays {"game_gizmos":false} hides them for a clean
   capture). viewport_get_debug_draw {"entity_id"} lists them as numbers:
   where a line starts and ends, a label's text, which script drew it.
   Paused, the last frame's shapes stay, so play_set_paused then
   viewport_get_debug_draw reads one frame's state.

Two captures a few seconds apart prove motion (dominoes mid-fall, animation
pose changes) better than one.

Wait for outcomes instead of sleeping or polling: editor_wait_for blocks until
one condition holds and returns met, elapsed_ms and the last value seen (a
timeout is met false, not an error):
- property: {"entity_id", "component":"Transform", "name":"position.1",
  "op":"<", "value":0} - a ball fell below the floor. Any component works the
  same, and script fields with component "Script" + type_name ("Score", name
  "value", op ">=", value 10); op "changed" waits for any change.
- entity: {"name_contains":"Enemy", "exists":false} - every enemy destroyed.
- log: {"contains":"Game Over"} - logged after the call (or after an after_id
  from logs_get_recent).

## Driving the game: synthesized input

Captures prove rendering. Only input proves gameplay - a player controller, a
jump, a trigger, a menu button.

1. input_get_state first. input_allowed false means the Game panel is not
   focused and NOTHING reaches the action map; the input tools focus it for you
   unless you pass focus_game_panel false.
2. input_send_keys {"keys":["w"],"frames":60} holds the keys for exactly that
   many frames and waits for them to elapse, so the effect is finished when the
   call returns; the default (one frame) is a tap, which is what
   Input.IsPressed sees. state down / up holds across several calls. Keys are
   always released at the end of a press, and when play stops.
3. Key names are the platform's, matched ignoring case, spaces and dashes:
   "w", "space", "left shift" or "lshift", "f1"; "ctrl+s" (or {"key":"s",
   "ctrl":true}) holds the modifier around the key as a real press does. A
   rejected name lists near misses.
4. Scripts only run in play mode - enter play first or nothing moves.
5. Pointer: input_send_mouse {x, y} (play mode, game pixels by default) moves
   a virtual pointer that the game, its UI and the editor all follow - the
   user's real cursor is not moved - and button / wheel click or scroll there.
   A point outside the Game panel is refused (the press would land on the
   editor). While it is set the user's mouse does not reach the editor, so clear
   it (clear:true) as soon as the test is done; it also clears itself when play
   ends. A virtual pointer also suspends a script's cursor lock; input_get_state
   reports the lock under cursor (lock_state, lock_active, hidden).
6. Touch: input_send_touch {x, y} puts a finger down at game pixels and lifts
   it after `frames` frames; to_x / to_y drag it there over those frames (a
   swipe, or an on-screen stick). finger 0-9 tells fingers apart; state down /
   move / up hold a finger across calls. The game reads it as a touch screen.
7. Gamepad: input_send_gamepad {"buttons":["South"],"axes":[{"axis":"Left X",
   "value":1}],"frames":30} drives the game's virtual gamepad, which actions
   bound to gamepad buttons and axes answer to as to a connected pad. Names are
   the ones input_list_actions shows; state down holds until an up or
   release_all, and play ending lets go.
8. editor_ui_click {x, y} clicks the EDITOR's own interface (client pixels of
   the editor window, edit or play mode) - a panel control no tool covers, such
   as a node of the Animation Controller window. button, double, a drag with
   to_x / to_y and wheel are supported; the pointer is released afterwards.
   Prefer a dedicated tool whenever one exists.

Prove it with numbers, not only pixels: scene_find_entities then
scene_get_bounds_batch (both allowed in play mode) before and after gives a
measurable delta. A displacement that matches speed x frames x frame time is
proof; a screenshot that "looks moved" is not.

Actions, not keys: scripts query action names (Input.GetAnalogValue("Horizontal")),
so a key only does something if an action is bound to it. input_list_actions
shows the bindings, input_map_action adds one. An action no binding points at
silently reads zero.

## Logs and profiling

- logs_get_recent (min_level "warn") after imports, scene loads and play
  sessions; contains filters by text. Pass the next_after_id of one call as
  after_id to the next to read only what was logged since (has_more says
  another page waits).
- stats_get: the frame as the statistics overlay shows it - fps, CPU submit
  and GPU ms, triangles and draw calls without the editor UI, GPU memory (the
  total against the budget, and memory.by_type: textures, render targets,
  buffers, uniform buffers, staging, swap chains and the renderer's internal
  memory, measured on Vulkan, Direct3D 12 and Metal; elsewhere textures and
  render targets are estimates and the other types are null; and
  memory.pool_free_bytes, the part of the total the renderer's pools hold
  free for new resources, which paging counts as room, on Vulkan and
  Direct3D 12), GPU paging, particle_collision (the casts particles made against physics
  colliders this frame, how many touched one, and the particles still waiting
  because graphics.particles.max_collision_casts ran out), and per view
  (scene_view, game) models, lights, shadow casters, particle_emitters (with
  lit_by_gi, the emitters whose particles took the Global Illumination's
  light), particles (with scene_collision_tested, the particle slots the view
  tested against its scene surfaces), lines_trails (the ones in view and
  the draws they took) and culling: drawn and culled models, submeshes,
  shadow casters (once for each light; a reused map draws none) and
  lights. One call returns all of it, and waits a few frames for the counts
  that only the GPU knows (clusters and the plants it culls). That wait holds
  up one frame, so do not call it in a loop while measuring frame times.
  The first check for
  "is this scene too heavy"; with vsync on the times include waiting for the
  display.
- gpu_eviction_test (developer profile) drives GPU paging on Vulkan, Direct3D 12
  and Metal: simulate_gpu leaves only gpu_mib of GPU memory free, evict_all takes
  textures down to their smallest mips, restore_all brings everything back and
  release frees the simulated reserve. The reserve counts the GPU's whole usage,
  while paging counts memory.pool_free_bytes as room: leave less free memory by
  that much to make textures drop. Read stats_get's paging block between
  frames to watch textures sharpen again; its short_reads counts the draws that
  got fewer mips than they read because GPU memory had no room.
- profiler_get_cpu_scopes says where the CPU time goes: per scope the time, the
  time outside the scopes it holds, the calls and the longest call, averaged
  over frames (60 is a good start). In play each script type has a scope per kind
  of call, such as Script/Update/Enemy or Script/Coroutine/Enemy, so prefix
  "Script/" lists what every script costs per frame and how much memory it
  allocates. Collision, animation and UI callbacks have no scope of their own.
  To split one script further, put using (Profiler.Scope("Enemy/Pathing"))
  around a part of it. script_allocated_bytes_per_frame should stay near 0 in a
  finished game: every byte brings the next garbage collection closer. The first
  call starts the profiler and returns no frames. The Profiler window shows the
  same as a table (Scopes).
- profiler_get_gpu_passes returns per-render-pass CPU/GPU milliseconds. Pass
  enable:true once to switch the GPU profiler on; one frame is noisy, so
  sample several times and average. Use a prefix filter to watch one pass.

## Project audit

- audit_run checks the whole project as the Project Audit window does: each
  asset's import settings against every settings profile, the settings
  themselves, what each profile deploys, the scenes, prefabs, materials and
  controllers (missing references, joints that cannot be made, components a
  profile turns off) and what the scripts' update methods and coroutines reach
  (entity searches, allocations, engine calls that allocate, instantiation,
  asset lookups by key, LINQ, reflection, blocking waits, file access, routine
  logging). It waits for the run (wait_ms) and returns the counts, the rules
  with the most issues and notes on what it could not check; while it runs it
  returns the stage, the item it reads and the share done. Run it before a
  deploy and after large changes.
- audit_get lists the issues worst first; filter by severity, rule, profile,
  area or search, and page with limit and offset. id returns one issue with why
  it matters and what to do; insight returns one of the report's tables
  (largest_assets, assets_by_type, unused_assets, textures, audio, meshes,
  profiles, deploys, deploy_contents, update_methods).
- audit_fix applies an issue's fix (fix_label says what it changes): import
  settings change as the inspector's Apply changes them and the asset compiles
  again; profile settings and content rules change as Project Settings and the
  Deploy window change them. {"ids":[...]} fixes the issues named,
  {"rule":"texture.uncompressed"} every issue of that rule that has a fix and
  is not ignored. Run audit_run again to confirm the fix.
- audit_ignore keeps an issue on purpose, with the reason, and audit_set_rules
  turns rules off or sets their thresholds per platform (audit_get_rules lists
  them). Both write settings/audit.cfg, which the project shares in version
  control: ignore only what the user agreed is fine.
- A script finding says what code an update method or a coroutine can reach,
  not how often it runs. Its lines lists every line of the method with the
  finding, and call_path how the per-frame call reaches it: read both before
  changing code that runs only on a rare condition. Error paths (code that
  throws, a catch, a branch that logs a warning or an error), the one-time
  setup of a cache and a coroutine's code outside its loops are not reported.
- Outside the editor, unravel-editor --project <folder> --audit <report.json>
  audits the project once its assets compiled, writes the report as audit_get
  sees it and quits; a report that could not be made has its error field set.

## Do

- Iterate visually: build a section, capture, fix scale/lighting/placement,
  recapture. Judging placement blind from numbers produces oversized props,
  floating meshes and lights aimed at the floor.
- Use scene_get_bounds_batch for cheap non-visual sanity checks between
  captures.

## Do not

- Do not screenshot at full scale by default - scale 0.5 is enough to judge
  composition and saves tokens.
- Do not leave a debug view, hidden overlays or a paused play session active
  when you finish.
- Do not treat a quiet log as success for physics/animation - only a capture
  (or two) proves motion.
- Do not conclude a control scheme works without an unbound control case: hold
  the key with the action unmapped and confirm nothing moves, then bind it and
  confirm it does. Without that, a script that reacts to everything looks
  identical to one that works.
- Do not leave a virtual pointer set or keys held when you finish.
