---
name: unravel-physics
description: >-
  UnravelEngine physics on Box3D and Bullet: rigid bodies, shapes, layers, casts, character
  controllers, joints, wheels, ragdolls, destructibles, collision and sensor callbacks,
  interpolation between fixed steps. Use when bodies ignore forces or fall through, contacts or
  exits go missing, characters or follow cameras stutter, joints, wheels and ragdolls misbehave,
  or destructibles break wrong.
---

# Unravel physics

Covers the physics system, its two backends and the physics components under
`engine/engine/physics/`, with their inspectors, gizmos and MCP tools in the editor. Joints,
wheels and ragdolls in depth: [joints-and-ragdolls.md](joints-and-ragdolls.md). Destructibles
(fracture, damage, islands, load, debris, drawing): [destruction.md](destruction.md).

## Gotchas

- The backend is a cold boot setting (`settings.physics.backend`, `boot_config.physics`):
  `physics_backend_type` `auto_detect` (Box3D, through `resolve_physics_backend`), `box3d` or
  `bullet`. It is persisted by value, so new values go last, and a change needs a restart.
- Bullet builds no joints and no ragdolls: play start warns once per feature and the
  inspectors say so. Joint and ragdoll work is Box3D work.
- Bullet's loops run on `bullet::task_scheduler`, never on `btCreateDefaultTaskScheduler()`: with that one, two
  processes running Bullet hang each other on Windows (`bullet_task_scheduler.h` says why). A step keeps
  its thread on the workers' cores (`platform::thread_cores_scope`), or its loops cross between two caches.
- Forces and torques reach dynamic bodies only, on both backends (`apply_force` returns early
  otherwise). A kinematic body moves through its transform; a velocity written to it is
  discarded by the next sync.
- Box3D's `b3Body_SetType` and `b3Body_SetMotionLocks` (when a fixed rotation turns on or off)
  recompute the mass from the shape densities and drop the authored mass: call
  `update_rigidbody_mass_and_inertia` after either. Symptom: an impulse barely moves a
  rotation-frozen body while acceleration and velocity-change modes still work. Read
  `b3Body_GetMass` first when a Box3D body ignores impulses.
- Box3D bakes entity scale into shapes (a scale change rebuilds them) and gives concave meshes
  contacts on static bodies only. `settings.physics.solver_iterations` is Bullet's; Box3D
  solves with `settings.physics.sub_steps` (4, clamped to 1..16) per fixed step.
- Box3D takes hulls of at most 128 faces and 128 edges. Every Box3D hull goes through
  `create_hull_within_limits` (`box3d_hull.cpp`), which tries fewer vertices until one fits and
  keeps the farthest points, so a detailed mesh's convex shape keeps its size. The refused
  attempts are not logged. Points that enclose no volume (a flat mesh) make no shape on Box3D and
  a warning that says so; Bullet keeps them as a plate of its collision margin.
- Bullet's contacts are springs: `get_contact_strength` scales the materials' stiffness and damping by the
  heavier body's mass, except in a character's contacts (its comment says why). Box3D does not read the
  material's stiffness and damping.
- Bullet rests convex mesh shapes and destructible pieces on its collision margin, about 4 cm
  higher than Box3D; its primitives and plants keep their size.
- Box3D moves a kinematic body to its transform by velocity, which it caps per step.
  `move_kinematic_transform` places the body at once instead when one step cannot carry the move
  (`step_carries`), which would stop short for good, and when the body is not `placed` yet: made,
  changed kind, or enabled again. Bullet has the same rule and limits. Its `dynamics_world_t` moves the
  body inside the step: contacts are solved at the old pose with the speed to the new one, since at the
  new pose a lift would push its load ahead of itself.
- A kinematic body moved between fixed updates (`OnUpdate`, an animation) goes there step by step: every step
  takes the share its time pays for (`kinematic_steps.h`), as with a character's queued moves, so its speed is even
  and friction holds what lies on it. A backend reads `physics_component::get_stepped_pose`, never the transform:
  the body trails its transform by up to a step and a frame. A move in a fixed update belongs to that step, and a
  teleport (over 100 m/s or 45 degrees a frame) goes there in one step. Static bodies and anchored destructibles below
  it in the scene go with its body (`get_pose_with_kinematic_parent`), as anything new that stands on one must, and
  so does a kinematic body below it that the fixed update moves (`start_kinematic_step`, after all others took
  their step). What hits a held destructible is measured from there too (`get_held_frame`), not from what is drawn.
- A joint's frames are measured from a kinematic body's transform, or from its body when the other body rides on it
  already (`get_attachment_pose`): the two poses must be of one moment.
- Box3D reuses a contact until its bodies have moved or turned enough. Kinematic bodies have that off
  (`may_keep_contacts`): on a platform that turns, what lies on it would drift outward.
- Box3D kinematic bodies never sleep. A body a moving kinematic body touches gets its sleep
  count restarted (`restart_sleep_count`), as `set_body_awake(true)` (C# `WakeUp`) does;
  without that, a crate a platform lets go of falls asleep in the air.
- `b3Body_SetTransform` wakes nothing: a crate asleep on a body moved with it hangs in the air. Static bodies, anchored
  destructibles and plants move through `place_static_body`, which wakes what they collide with where they leave and
  where they arrive. A body that a move leaves in the air is woken with `restart_sleep_count`: `b3Body_SetAwake` alone
  leaves an awake body its count, and one about to sleep freezes in the air under weak gravity.
- Casts and overlaps go through `physics_system`: `make_cast_query` makes the direction unit
  length, cuts the length to `MAX_QUERY_DISTANCE` (where C#'s default `Mathf.Infinity` lands)
  and drops NaN or zero input. Box3D asserts on a non-finite translation, so no caller runs a
  backend cast directly.
- `RaycastHit.point` is the contact on the surface hit, for shape casts too (not the shape's
  centre), and `distance` is how far the ray or shape travelled before it touched.
- Exits for a destroyed entity come from the `scene::destroy_entity` funnel, which announces the
  subtree on `on_pre_destroy` while everything is intact; an entt `on_destroy` hook may not read
  other components. Nothing destroys an entity with a raw `registry.destroy()`. By default only
  the sensor exit is raised; a body asks for the collision exit with
  `contact_event_flags::collision_exit_on_destroy`.
- A new collision event type is dispatched in both backends (`dispatch_contacts`) and forwarded
  by `script_system` (an `on_*` function and its cached `internal_n2m_*` method) through
  `engine/engine/scripting/ecs/components/script_component.cpp` to the `internal_n2m_*` method in
  `engine_data/data/scripts/scene/components/ScriptComponent.cs`.
- A Physics component added or reset in the editor starts with the shape of its entity's model (`make_shape_for_mesh` in
  `engine/engine/physics/shape_fit.h`, called by `add_new_component`, entity_actions.cpp): a sphere, capsule or cylinder for the
  built-in shapes of that kind, else the box of the bounds. A destructible and a joint's anchor get none. A component made by code or by a script starts without one.
  `find_body_shape_problem` says why a body collides with nothing; the Inspector's note on Shapes, its Fit to Model
  button and audit rule `physics.body_without_shape` read it, so a new exception goes there.
- A body's collision category is its entity's `layer_component` (the default layer without
  one) and its mask the component's collision mask; Box3D needs each side to accept the other.
  Layer constants come from `layer_reserved`, never literal bits.
- Poses the physics system writes to show movers between steps go through `place_pose`, which
  keeps `dirty_ids::physics` as it was. A write that raises the flag is a teleport to the
  backend, so an interpolated pose never raises it.
- Characters interpolate by default (`character_controller_component` `interpolate`), dynamic
  bodies only with `physics_component` `interpolate` on (off by default, as in Unity). A camera
  following a body that does not interpolate stutters at any frame rate that beats against the
  fixed step.
- A character move made outside a fixed update is queued and every step takes its share by
  time (`take_step_move`); a move made inside a fixed update goes straight to the backend.
  Frame-sized moves per step make the steps uneven, which interpolation shows as a wobble.
- A character pushes a dynamic body only through its backend's `push_dynamic_bodies` (at most
  `push_strength` newtons), one-sided. The solver treats the character's own object as
  immovable and shoves a body of any mass out of an overlap with it, so both backends keep the
  character out of the bodies beside it (`keep_off_dynamic_bodies` on Box3D, `step_out_of_body`
  on Bullet). A change to the walk is checked with a body too heavy to push.
- `ApplyImpulse` on a character: the vertical part goes to the backend's own vertical speed, the
  horizontal part to the component's knockback, which both backends add to each step's walk. What
  is in the way takes it down to the speed it gives way at (`stop_at_obstacle`), and
  `slow_knockback` wears the rest off. A surface within the slope limit is never in the way, nor
  pushed by the walk.
- The body a character stands on carries it (`character_ride.h`), whatever moves that body: an animation, a
  script in any update, the simulation. A step hands the backend how far the place under the feet goes
  (`character_ride::step_move`), which walls still stop; between steps the character is shown moved along with the
  ground. That move is no walk and is not in `velocity`: walks, pushes and knockbacks are relative to the
  ground. A jump or a step off the edge keeps its speed (`get_leaving_velocity`: without what a parent of the
  character goes on moving it). A new way to teleport a character ends its ride (`end_ride`), and
  terrains, plants, ragdolls and other characters carry nothing.
- A character's ride has both poses of its ground: `stepped_ground` is where the ground's body is and
  `seen_ground` where its transform is. The steps take the character to the first and it is drawn on the second. A
  character whose parent moves the ground too (`goes_with_parent`) is with the transform in the air, so take-off and
  landing cross the gap (`begin_ride`).
- A character's contacts have no friction, on both backends: its own object is immovable, so with friction
  one that stands on a raft or a crate would hold it in place.
- In C#, an interpolated character's `transform.position` trails `CharacterController.position`
  (where the last step left it) by up to one step. Scripts place a character with `Warp`.
- The cylinder primitive mesh is 2 m tall and 1 m across; a physics cylinder is 1 m long by
  default, so a scaled cylinder primitive needs `{"type":"cylinder","length":2}`.
- A Box3D assert breaks into the debugger. Cone limits and wheel steering are guarded in the
  backend ([joints-and-ragdolls.md](joints-and-ragdolls.md)); any new call into Box3D with
  angles, lengths or directions validates them before the call.

## How it works

- Frame order (`frame_update_priority` in `engine/engine/events.h`): `physics_system` steps in
  `on_frame_update` at `physics`, after the scene-system band (animation, root motion) and
  before scripts, so kinematic bodies and ragdoll hitboxes follow this frame's pose and
  scripts see the stepped world. At `physics_riders`, between script Update and LateUpdate, and
  at `physics_late`, after LateUpdate, characters are shown where the ground a script moved took
  them; at `physics_late` `show_moved_ragdolls` also shows again every ragdoll whose model a
  script moved since.
- Nothing steps unless `play_mode::is_simulation_running()`. The first running frame and a
  paused simulation run with dt 0: no steps, but ragdolls are still captured and shown,
  because the animation poses their bones every frame. `on_play_begin` resets the step runner
  and every mover's motion, then calls the backend's own `on_play_begin`.
- `fixed_step_runner` (`physics_system.h`) runs the steps a frame's game time pays for
  (`physics_system::get_fixed_steps`: the project's `settings.physics.fixed_timestep` and
  `max_fixed_steps`, or what scripts set through `Time` for the play session). Time beyond the most
  steps a frame runs is dropped, so physics and OnFixedUpdate run in slow motion below
  `1 / (step * max steps)` fps.
  During the steps a mover's transform holds where it really is; afterwards it is placed between
  the last two step poses by `get_step_fraction()`. A changed local pose is a teleport and
  restarts the motion; the same local pose somewhere else was carried by a moving parent. A body
  shows its rotation between steps; a character's rotation is the scripts'.
- The offset of a Box3D mover plane (`b3PlaneResult`) is how deep the capsule overlaps the surface where it
  stands, not a place in the world: the separation is its negative.
- Box3D's character controller is a capsule mover (`b3World_CastMover`,
  `b3World_CollideMover`, `b3SolvePlanes`) with a kinematic proxy body, so sensors and
  dynamic bodies still see it.
- Both backends hand what touches in a step to `contact_events`
  (`engine/engine/physics/backend/contact_events.h`), which holds the rules: which pairs are tracked
  (`contact_event_flags` on the component), which begin and end, and the ends owed when a side goes away.
  Only entities marked `hears_collisions` or `hears_sensors` are told, and a backend looks for nothing while
  no entity has the mark: a script component sets it while a script overrides such a callback. An entity that is
  turned off begins no contact, though a terrain's or a plant's colliders stand until their system takes them away.
  It reports to a `contact_listener`: the scripts' (`script_system::on_collision_enter`,
  `on_sensor_enter`, ...), or a recorder in the suites (`physics_backend::set_contact_listener`).
  `dispatch_contacts` runs it after the step, and `on_joint_break` beside it.
- A contact point's `speed` is how fast the two came at each other before the step stopped them. A character
  has no velocity to read, so its side is what it tried to move at in this step (`add_approach`) or, where no
  surface stopped that yet (`meet_surface`), in the one before. Ground it can stand on stops its fall, not its
  walk: the seams of a level floor are no impacts.
- Static colliders that have no `physics_component` come from their systems while the simulation
  runs (`physics_system::find_running_backend`): terrain tiles (`set_terrain_colliders`) and
  plants (`update_foliage_colliders`, by plant id). Plants collide only near bodies that may move,
  sleeping ones included (distances in `engine/engine/foliage/foliage_collision.h`), so a ray far
  from every body passes through a forest. Rays, casts and contacts report the owning entity.
  An entity has one contact with another however many of its tiles, plants or parts touch. Sensors report neither
  terrain nor plants. Removing a plant wakes the bodies around it.
  Both are removed when their component goes and reset at play begin and end.

## Procedures

- A ragdoll looks wrong: compare its drawn bones with its bodies before tuning
  ([joints-and-ragdolls.md](joints-and-ragdolls.md), "Reading a ragdoll").
- A body ignores forces: check its type (dynamic only), then on Box3D its mass
  (`b3Body_GetMass` against the authored mass), then its motion locks.
- A new backend feature: implement it in both backends, or have the other warn once at play
  start and the inspector say so, as Bullet does for joints.
- A stutter: compare the mover's `interpolate` flag, then whether something writes its
  transform every frame (a write restarts the motion), then the camera's update order.

## Verify

- `unravel-tests --suite "shape fit"` runs the collider fitted to a model.
- `unravel-tests --suite physics` runs "physics contacts / destroy funnel";
  `--suite box3d` runs "box3d backend smoke" (forces, mass, kinematic, characters,
  interpolation on both backends) and "box3d joints and ragdolls"; `--suite joints` runs the
  latter alone; `--suite destruction` runs the destructible suites; `--suite "bullet task"` the threads Bullet
  steps on.
- Play-mode smoke: bodies collide and come to rest, sensors fire enter and exit, the
  character walks and steps, and ending play leaves no bodies (MCP `physics_world`).
- Profiler scopes `Physics/*` (`Physics/Box3D/Simulate Step`, `Physics/Fixed Update`,
  `Physics/Ragdolls/Show`) for cost.

## Entry points

| Purpose | Path |
|---------|------|
| System, fixed steps, interpolation | `engine/engine/physics/ecs/systems/physics_system.h` |
| Backend interface and factory | `engine/engine/physics/backend/physics_backend.h`, `engine/engine/physics/backend/physics_backend_factory.cpp` |
| Box3D backend | `engine/engine/physics/backend/box3d/box3d_backend.cpp` |
| Bullet backend, its threads | `engine/engine/physics/backend/bullet/bullet_backend.cpp`, `engine/engine/physics/backend/bullet/bullet_task_scheduler.h` |
| Components | `engine/engine/physics/ecs/components/` |
| Shape of a new body, bodies without one | `engine/engine/physics/shape_fit.h` |
| Shared types, `stepped_motion` | `engine/engine/physics/physics_types.h` |
| Characters on moving ground | `engine/engine/physics/ecs/systems/character_ride.h` |
| Ragdoll capture and show | `engine/engine/physics/ecs/systems/ragdoll_poses.h` |
| Destructibles: damage, islands, debris, drawing | `engine/engine/physics/destruction/destruction_system.h` |
| Inspectors | `editor/editor/hub/panels/inspector_panel/inspectors/inspector_physics_components.h`, `editor/editor/hub/panels/inspector_panel/inspectors/inspector_physics_shape.h` |
| Gizmos (physics, character, joints and ragdolls, destructibles) | `editor/editor/hub/panels/scene_panel/gizmos/gizmos/` |
| MCP tools (`physics_world`, `physics_ragdoll`, `physics_destruction`) | `editor/editor/system/mcp/mcp_tools_physics.cpp` |
