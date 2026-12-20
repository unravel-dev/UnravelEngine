# Destructibles

Box3D only: on Bullet a destructible is one static compound of its piece hulls that never
breaks (play start warns once). Code: the asset `engine/engine/physics/destruction/destructible.h`,
the cutter `editor/core/asset_compiler/fracture/`, the graph `destruction_graph.h`, the run-time
state `destructible_runtime.h`, the system `destruction_system.h`, the component
`engine/engine/physics/ecs/components/destructible_component.h`, the Box3D bodies in
`box3d_backend.cpp` (`sync_destructible_islands`).

## The asset

- A `.destructible` file is a recipe (`destructible_recipe.h`): the source model, a pattern
  (uniform, clustered, radial, slices, bricks), counts, a seed, the interior material. The
  editor cuts the model when the asset compiles (`compile<destructible>`); the game loads only
  pieces, bonds (shared faces with area and centroid), chunks, per-piece Box3D hulls, one baked
  compound of all hulls, and a pieces mesh with one bone per piece.
- The pieces mesh keeps the model's material slots and adds one, `interior_slot`, for the faces
  the cut opened. The asset loader builds it (`prepare_pieces_mesh`); a suite without a
  graphics device passes `false` so no GPU buffers are made.
- The cut is deterministic for a seed. The compile waits for the source model to compile; an
  uncompiled model fails the compile with an error.

## In play

- Nothing is made for an undamaged held object: Box3D gets one static body with the baked
  compound, and the model draws as usual. The first damage makes the run-time state
  (`ensure_runtime`), with island 0 the kept part.
- Damage waits on the component (`queue_damage`, at most `max_damage_requests`) until the end
  of a physics step (`destruction::end_step`): hits the step reported (Box3D hit events, the
  impulse is the pair's reduced mass times the approach speed; a pair of bodies hits once a
  step, with its hardest event) and scripts' `apply_damage`. A hit reaches about
  a piece (`get_piece_size` at the object's scale) beyond the other body's pressing radius (half the narrowest side of
  a moving body's bounds, 0 for a static one) and is full within that radius, so a ball the
  size of two bricks breaks both.
  `physics_system::explode` pushes the bodies it reaches, then damages destructibles at once
  (`destruction::explode`, past the queue, so a full queue never drops a blast), which throws
  the parts it breaks off itself.
- Units: an impulse (newton seconds) spreads over the reached bonds' area, weighted by
  `1 - d / radius`; the material's Fracture Strength is newton seconds per square meter.
  A bond keeps its face's normal, so `destructible_bond::get_area_at` measures the face at the
  object's scale: a stretch along the face grows it, a stretch across it does not.
  Bond health never grows back. `apply_damage_per_area` (explosions) takes its value off each
  bond times the weight, and throws what it breaks off as a blast does. Damage and a blast's
  throw fade by one rule, `get_reach_weight` (destruction_graph.h).
- Islands split by breadth-first search over unbroken bonds. A part holding an anchored piece
  stays in its island, so held pieces stay one static part even with every bond broken.
  Islands that split off get dynamic bodies at once, moving as the part they left, plus their
  share of the damage's push (`add_push_velocities`): the parts that break off a held island
  within the damage's reach of its point share it, weighted `1 - d / reach`, with the pusher's
  mass (a hit's other body), so they go no faster than it came; the parts of a moving island
  share it with what is left of it. A moving body took a hit's momentum in the
  contact already, so hits on dynamic islands push nothing.
- A part that breaks off a held island leaves where nothing stands (`free_held_launches`,
  after every push and blast of the split is added): its bonds name the pieces it touched,
  and those still standing where they were (the held part and the other parts of the same
  split, `find_standing_islands`) block the ways to them (`get_blocking_sides`, the bond
  normal through the inverse scale). `get_free_velocity` takes off what drives the part into
  one of them faster than that one leaves. A brick a ball meets at a slant leaves through the
  wall's back instead of wedging against the bricks beside and below it, where friction stops
  it within a step, while the parts of a thick object pushed through together leave together;
  the same works for any cut.
- The body that pushed parts off a held island goes on with them (`request.pusher`, the
  backend's own body handle): `end_step` calls `physics_backend::carry_on_pusher`, which raises
  its speed along the parts' momentum to that of the nearest part. The solver already stopped
  it against the static wall in that step; without the carry a ball bounces off the hole it
  made. Bullet breaks nothing, so its carry does nothing.
- A blast (any per-area damage) throws what it breaks off a held island itself
  (`add_blast_velocities`): its impulse per area times the faces of the part's box that look
  at it and that no standing piece covers, while any are (`get_blast_push`), so a brick blown
  out of a wall flies straight out of it. A push at each part's nearest point, as the backend
  gives a free body, would drive packed pieces sideways into each other, where they stop
  within a step. A moving island takes the backend's push before it breaks, and its parts
  keep it.
- Anchors: Bottom holds pieces within `anchor_height` of the lowest point; Static Contact
  holds pieces that overlap static colliders when the run-time state is made (needs
  `physics_system` in the context, so suites skip it); None makes the whole object one dynamic
  body from the first step.
- Load (`load_strength` on the physics material, pascals, 0 = any weight): after bonds break,
  each piece's weight flows to the held pieces along the bonds that lead closest to them
  (`destruction_graph::find_overloaded_bonds`), and bonds carrying more than strength times
  area break, one round a step, so collapses cascade.
- Debris (`destructible_runtime::is_debris`): an island that broke off and rests
  `debris_delay` seconds or lives `debris_lifetime` seconds is cleared (`graph.remove_island`,
  body destroyed) and shrinks over `debris_shrink_time`. Island 0 (a split keeps the heaviest
  part there) is the object itself and never clears while it holds half the pieces or more.
  `settings.physics.max_debris_bodies` caps bodies across the scene, oldest first. Islands
  under `small_debris_volume` use a negative collision group: they do not hit each other.
- Breaks: each new island is a `destructible_break` record; `destruction::show` raises
  `ScriptComponent.OnBreak` and places `break_effect` for records of at least
  `break_event_min_mass`, scaled by the cube root of the volume and destroyed after
  `break_effect_lifetime`.
- Play begin resets run-time states, which drops damage queued in edit mode; play end
  (`destruction::end_play`) clears pose overrides and releases the pieces meshes.

## Drawing

- A broken object draws through `model_component`'s pose override: a copy of the model whose
  LOD is the pieces mesh, with a world matrix per piece as its bones. Render code reads
  `get_drawn_model()`, never `get_model()`, for what is drawn. While overridden the model is
  not static and ignores `bounds_anchor_`.
- A bone is `T(island position) * R(island rotation) * S(scale)`; a clearing piece is scaled
  about its centre of mass.
- `destruction::show_exploded` draws the pieces pushed apart in edit mode (the inspector's
  Explode slider); the first playing frame draws the object whole again.

## Navigation

- A held destructible is one `nav_source_kind::destructible` source in every geometry mode
  (it stands in for its model): every piece while whole, then the pieces of anchored islands.
  The source hash changes when pieces leave, so a Nav Mesh Volume that rebuilds on geometry
  changes rebuilds those tiles. An object with no anchors is left out, as dynamic bodies are.

## Verify

- `unravel-tests --suite destruction` runs "destruction fracture" (the cutter) and
  "destruction runtime" (damage, islands, debris, budget, repair, explosions, impacts, load,
  drawing, navigation, Bullet). The runtime fixture drives `begin_step`, the backend's sync,
  simulate, sync and dispatch, `end_step` and `show` itself: the runner has no physics system.
- MCP `physics_destruction` reads stats and applies damage in play; `physics_world` counts
  destructibles and debris bodies.
