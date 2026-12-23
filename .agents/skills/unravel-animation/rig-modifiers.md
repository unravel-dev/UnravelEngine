# Rig modifiers (IK and spring bones)

Components: `engine/engine/animation/ecs/components/ik_components.h` (two-bone, chain,
look-at, foot IK, spring bones). Runner: `engine/engine/animation/ecs/systems/rig_system.h`.
Solvers: `engine/engine/rendering/ecs/systems/ik_solvers.h`. Editor:
`editor/editor/hub/panels/inspector_panel/inspectors/inspector_rig_components.cpp`,
`editor/editor/hub/panels/scene_panel/gizmos/gizmos/gizmo_rig_components.cpp`.

## Non-destructive solve

- `before_skinning` solves on top of the animated pose, skinning reads the result, and
  `after_skinning` puts the input pose back. In the scene being played the solved pose is held
  through the render and comes back right before the next animation update (`restore_deferred`),
  unless something moved the entity in between. The class comment of `rig_system` has the rest.
- Edit-mode reads (MCP queries) see the animated pose; play-mode reads before the animation
  update see the last rendered one. Entities no modifier changed are not touched.

## Order

- Modifiers run parents first: by the hierarchy depth of the highest joint each writes, ties
  in `rig_modifier` order (foot, two-bone, chain, look-at, spring). A look-at turning the chest
  runs before the hand IK on that arm, and the hand still lands.
- Chain walks go through `ik_get_chain_parent` in solvers, rig, gizmos and inspectors alike: a
  chain on a skinned bone ends below the armature container, plain entity hierarchies walk any
  parent.

## Threads

- `before_skinning` runs per character group on the thread pool once there are
  `MIN_PARALLEL_GROUPS` groups. A group is a character with every character nested in its
  bones; its jobs keep the parents-first order, and it writes only inside its own hierarchy.
- World transforms resolve lazily into caches without synchronization, so what groups read but
  none writes (the roots' ancestors, targets, poles, colliders) is resolved on the main thread
  first. Any new pool pass that reads world transforms of entities sharing an ancestor calls
  `transform_component::resolve_shared_ancestors()` first, as `model_system` does.
- A group whose target sits in another group's hierarchy runs after the parallel groups and
  sees that character's solved pose. A frame where a joint lies outside its group (above a
  root, in another character) runs serially in one shallowest-first list.
- Ground probes run from several threads: between steps both physics backends answer
  read-only queries (Box3D documents its spatial queries as read-only; Bullet is built with
  `BT_THREADSAFE`). Probes need the physics world, so foot IK grounds only in the scene being
  played.
- A new modifier writes only its own joints and lists every entity it reads in
  `for_each_rig_reference`.

## Smoothing and weights

- `smoothing` is a time constant, frame-rate independent; 0 snaps, and two-bone and chain IK
  default to 0. The weight eases with it.
- Two-bone and chain IK keep an `ik_goal_state` that follows its target at once. With smoothing,
  the start (at the animated effector) and a swap to another target entity ease over, and a lost
  target holds the last goal while the weight fades out.
- Look-at turns toward its target with the constant, so it trails a moving target.
- A modifier that stops running (inactive entity, no joints) resets and fades back in.
- A modifier at weight 0 whose output has faded out is left out of the frame entirely (no
  pose save, no solve, no ground probes), so switching rigs off by weight costs nothing.
- Springs step at a fixed 60 Hz (`SPRING_STEP`) and show their joints interpolated between
  steps.
- Goal, weight and spring state are runtime state, not serialized. A serialized field has the
  same name in SAVE and LOAD.

## Verify

`unravel-tests --suite ik` ("ik solvers"). Prefer two-bone IK for limbs: CCD converges slowly
when a chain retracts.
