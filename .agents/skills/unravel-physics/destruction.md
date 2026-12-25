# Destructibles

Code: the asset `engine/engine/physics/destruction/destructible.h`, the cutter
`editor/core/asset_compiler/fracture/`, the graph `destruction_graph.h`, the run-time state
`destructible_runtime.h`, the system `destruction_system.h`, the component
`engine/engine/physics/ecs/components/destructible_component.h`, the Box3D bodies in
`box3d_backend.cpp` (`sync_destructible_islands`).

## Contents

- [The asset](#the-asset)
- [In play](#in-play)
- [Drawing](#drawing)
- [Navigation](#navigation)
- [Verify](#verify)

## The asset

- A `.destructible` file is a recipe (`destructible_recipe.h`): the source model, a pattern
  (uniform, clustered, radial, slices, bricks), counts, a seed, the interior material. The
  editor cuts the model when the asset compiles (`compile<destructible>`); the game loads only
  pieces, bonds (shared faces with area and centroid), chunks, per-piece Box3D hulls, one baked
  compound of all hulls, and a pieces mesh with one bone per piece.
- The pieces mesh keeps the model's material slots and adds one, `interior_slot`, for the faces
  the cut opened. The asset loader builds it (`prepare_pieces_mesh`); a suite without a
  graphics device passes `false` so no GPU buffers are made.
- The cut is deterministic for a seed. A model that has not compiled yet, or cannot be cut
  (skinned, no triangles), leaves the asset without pieces and with a warning in its report. The
  asset depends on the model's compiled file, so it is cut once that is written.
- Pieces per platform: a profile's `physics.max_destructible_pieces` (Max Destructible Pieces, 0 =
  the recipe's count; phones and browsers start at 300) caps what its deploy cuts. The deploy step
  "Cooking Destructibles" (`editor/core/deploy/destructible_variants.cpp`, the model of the foliage
  cooks) cuts a variant into the profile's cache (`get_profile_destructible_folder`) only for a
  destructible whose editor compile has more pieces. `cut_mesh_within` scales the recipe's counts
  down by one share (`scale_piece_count`: radial rings and sectors, slice count, brick size, piece
  count), so the layout stays the recipe's, and cuts again while the result is above the cap, at
  most `MAX_PIECE_LIMIT_CUTS` times; a cut that stays above it is kept with a warning. The
  variant's manifest carries `max_pieces=N`. The project audit's piece rule counts the pieces of
  each profile's build.
- With more than one chunk, each chunk gets one hull around its pieces, unless that hull holds more
  than 1.5 times their volume (`MAX_CHUNK_HULL_GROWTH`, a chunk bent around an opening): then its
  pieces collide on their own hulls. A change to what the compile writes bumps
  `get_format_version<destructible>()`, which recompiles every destructible. That version folds in
  the mesh format's, so a change to how meshes save (or to their distance field bake) recompiles
  destructibles too.
- GI parts: when the source model has a distance field, the compile makes a binary tree of parts
  per chunk. The first parts are the chunks, and the widest unsplit part splits at its pieces'
  median until every unsplit part is at most `GI_PART_SIZE` wide or one piece, or `MAX_GI_PARTS`
  are unsplit. Every part, split or not, is an unskinned submesh of `gi_mesh_data` with its own
  field and cards, in cut space (the object's space stretched by the cut scale, which the
  placement undoes). The limits and field resolutions are the constants in `destructible_build.h`.
- A GI part's cards take its slot's sidedness from the model's own cards (the cut faces follow
  the first slot unless the recipe names an interior material).
- GI parts list their pieces in `gi_part_pieces` (each part one range) and never reorder the
  pieces: piece order is chunk order, and physics depends on it.

## In play

- Nothing is made for an undamaged held object: Box3D gets one static body with the baked
  compound, and the model draws as usual. The first damage makes the run-time state
  (`ensure_runtime`), with island 0 the kept part.
- Damage waits on the component (`queue_damage`; past `max_damage_requests` a stronger request
  replaces the weakest) until the end of a physics step (`destruction::end_step`): hits the step
  reported (Box3D hit events; a pair of bodies hits once a step, with its hardest event) and
  scripts' `apply_damage`. A hit is full within the other body's pressing radius (half the
  narrowest side of a moving body's bounds, 0 for a static one) and reaches about a piece
  (`get_piece_size` at the object's scale) beyond it.
- `physics_system::explode` pushes the bodies it reaches, then damages destructibles at once
  (`destruction::explode`, past the queue, so a full queue never drops a blast).
- Units: an impulse (newton seconds) spreads over the reached bonds' area; the material's
  Fracture Strength is newton seconds per square meter. `apply_damage_per_area` (explosions)
  takes its value off each bond. Damage and a blast's throw fade by one rule, `get_reach_weight`
  (`destruction_graph.h`). A bond's face is measured at the object's scale
  (`destructible_bond::get_area_at`). Bond health never grows back.
- Shapes after a break (`sync_destructible_islands`): an island that holds a whole chunk with a
  hull, none of whose pieces has a shape yet, collides on that hull, the held part as well as a
  part that broke off; every other piece on its own hull. A chunk hull names no piece: a hit on
  it lands on the nearest piece, and a ray reports `part` -1.
- Islands split by breadth-first search over unbroken bonds. A part holding an anchored piece
  stays in its island, so held pieces stay one static part even with every bond broken. The
  other parts get dynamic bodies at once, moving as the part they left.
- A push (`add_push_velocities`) is shared by the parts that break off a held island within its
  reach and by the pusher's mass, so none leaves faster than the pusher came; the parts of a
  moving island share it with what is left of it. A hit on a dynamic island pushes nothing: the
  contact gave it the momentum already.
- A blast (any per-area damage) throws what it breaks off a held island itself
  (`add_blast_velocities`): its impulse per area on the faces that look at it and that no
  standing piece covers (`get_blast_push`). A push at a part's nearest point would wedge packed
  pieces into each other. A moving island takes the backend's push before it breaks, and its
  parts keep it.
- `free_held_launches` runs after every push and blast of a split is added: it takes off a launch
  what drives the part into pieces that still stand (`find_standing_islands`,
  `get_blocking_sides`) faster than they leave (`get_free_velocity`), or friction stops the part
  within a step.
- The body that pushed parts off a held island goes on with them (`request.pusher`, the backend's
  own body handle): `end_step` calls `physics_backend::carry_on_pusher`, because the solver
  stopped the body against the static wall in that step.
- A loose part collides half a millimeter smaller on each side than it is drawn (`create_part_shape`):
  a part exactly as large as its hole catches on the edges it slides past, by rounding alone. What
  still stands keeps its full size, so no ray passes between two pieces.
- Anchors: Bottom holds pieces within `anchor_height` of the lowest point; Static Contact
  holds pieces that overlap static colliders when the run-time state is made (needs
  `physics_system` in the context, so suites skip it); None makes the whole object one dynamic
  body from the first step, as does an anchor that holds no piece, with a warning.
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
- `show_pieces` places the pieces only when an island's drawn frame or size, or the island
  version, changed since the last draw (`drawn_islands`, `drawn_version`), so a broken object at
  rest sends no new bones and is no mover (skill `unravel-rendering`,
  [skinned-draws.md](../unravel-rendering/skinned-draws.md)).
- `destruction::show_exploded` draws the pieces pushed apart in edit mode (the inspector's
  Explode slider); the first playing frame draws the object whole again.
- GI places nothing of the pieces mesh, which is skinned. The asset's load makes the GI parts mesh
  beside it (`prepare_gi_mesh`), and `show_pieces` gives the model the largest parts whose pieces
  all stand in one island drawn at full size (`model_component::set_pose_override_gi`), which
  `surface_cache_system` places instead of the model's submeshes. An unsplit part that lost a
  piece, and debris clearing away, leave GI; a whole object keeps its model's field.

## Navigation

- A held destructible is one `nav_source_kind::destructible` source in every geometry mode
  (it stands in for its model): every piece while whole, then the pieces of anchored islands.
  The source hash changes when pieces leave, so a Nav Mesh Volume that rebuilds on geometry
  changes rebuilds those tiles. An object with no anchors is left out, as dynamic bodies are.

## Verify

- `unravel-tests --suite destruction` runs "destruction fracture" (the cutter) and
  "destruction runtime" (damage, islands, debris, budget, repair, explosions, impacts, load,
  drawing, navigation). The runtime fixture drives `begin_step`, the backend's sync,
  simulate, sync and dispatch, `end_step` and `show` itself: the runner has no physics system.
- MCP `physics_destruction` reads stats and applies damage in play; `physics_world` counts
  destructibles and debris bodies.
