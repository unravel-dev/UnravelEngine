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
- Pieces per platform: a profile's `physics.max_destructible_pieces` (Max Destructible Pieces, 0 =
  the recipe's count; phones and browsers start at 300) caps what its deploy cuts. The deploy step
  "Cooking Destructibles" (`editor/core/deploy/destructible_variants.cpp`, the model of the foliage
  cooks) cuts a variant into the profile's cache (`get_profile_destructible_folder`) only for a
  destructible whose editor compile has more pieces; `cut_mesh_within` scales the recipe's counts
  down by one share (`scale_piece_count`: radial rings and sectors, slice count, brick size, piece
  count) and cuts again until it fits, so the layout stays the recipe's. The variant's manifest
  carries `max_pieces=N`. The project audit's piece rule counts the pieces of each profile's build.
- With more than one chunk, each chunk gets one hull around its pieces, unless that hull holds more
  than 1.5 times their volume (`MAX_CHUNK_HULL_GROWTH`, a chunk bent around an opening): then its
  pieces collide on their own hulls. A change to what the compile writes bumps
  `get_format_version<destructible>()`, which recompiles every destructible. That version folds in
  the mesh format's, so a change to how meshes save (or to their distance field bake) recompiles
  destructibles too.
- GI parts: when the source model has a distance field, the compile makes a binary tree of parts
  per chunk: the chunk is the root (the first parts, one per chunk), and a part wider than
  `GI_PART_SIZE` (0.5 m at the cut scale) splits at its pieces' median along its longest side, the
  widest first, until at most `MAX_GI_PARTS` parts are unsplit. Every part, split or not, is an
  unskinned submesh of `gi_mesh_data` with its own field and cards; the triangles are laid out
  leaf after leaf, so a split part's submesh spans its halves' and no triangle is stored twice.
  The mesh is in cut space (the object's space stretched by the cut scale, which the placement
  undoes), so a field's voxels are as wide on every axis where the object is drawn. A part's
  voxel is its longest side over `GI_PART_RESOLUTION` (8), finer where that leaves its thinnest
  side fewer than `GI_PART_THICKNESS_VOXELS` (3, so a wall does not leak light), and never finer
  than the model's own finest field voxel times the largest cut scale. A part's cards take its
  slot's sidedness from the model's own cards (the cut faces follow the first slot unless the
  recipe names an interior material), so GI finds them compiled. The tree stores about
  twice the fields of its leaves alone, so that a mostly standing object puts a few large parts
  into GI instead of every leaf with its cards. Parts list their pieces in `gi_part_pieces`
  (each part one range) and never reorder the pieces: piece order is chunk order, and physics
  depends on it.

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
- Shapes after a break (`sync_destructible_islands`): an island that holds a whole chunk with a
  hull, none of whose pieces has a shape yet, collides on that hull, the held part as well as a
  part that broke off; every other piece on its own hull. A chunk hull names no piece: a hit on
  it lands on the nearest piece, and a ray reports `part` -1.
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
- `show_pieces` places the pieces only when an island's drawn frame or size, or the island
  version, changed since the last draw (`drawn_islands`, `drawn_version`): a broken object at
  rest gives the model no new bones, so its palettes keep their rows and it is no mover
  (unravel-rendering, gpu-features.md "Skinned draws"). While some pieces move, the model
  rebuilds and the palette buffer packs only the bones that changed
  (`model_component::get_skinning_changes`).
- `destruction::show_exploded` draws the pieces pushed apart in edit mode (the inspector's
  Explode slider); the first playing frame draws the object whole again.
- GI: the pieces mesh is skinned, so GI places none of it. The asset's load makes the GI parts
  mesh beside the pieces mesh (`prepare_gi_mesh`, GPU buffers for the card captures), and each
  time the pieces are placed `show_pieces` gives the model the largest parts whose pieces all stand
  in one island drawn at full size, at that island's frame times the inverse cut scale
  (`model_component::set_pose_override_gi`): a part that does not stand whole gives its halves in
  its place (`make_gi_parts`). `surface_cache_system` places
  those parts in place of the drawn model's submeshes (identity bits 14 and 15). An unsplit part
  that lost a piece, and debris clearing away, leave GI; a whole object keeps its model's field.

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
