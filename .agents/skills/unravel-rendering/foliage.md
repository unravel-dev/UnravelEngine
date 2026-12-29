# Foliage reference

Plants drawn without an entity each: Foliage components (`engine/engine/foliage/ecs/`), their types and stores
(`engine/engine/foliage/`), the passes in `engine/engine/rendering/pipeline/deferred/pipeline_foliage.cpp` and the
shaders in `engine_data/data/shaders/foliage/`. The suite "foliage" checks the C++ and shader mirrors named here.

## Contracts

Plants and their meshes:

- An instance carries the plant's index, its LOD dither and its bend (i_data0); the FOLIAGE vertex variants read the
  plant and its cell's box from the store at stage 7, the skinning palette's, which a plant's draw never binds. A change
  to the record changes `foliage_instance` in `foliage_store.h` and `foliage/foliage_instance.sh` together.
- The FOLIAGE variants take no extra vertex inputs: a second stream or more attributes cost every plant's vertex fetch
  in every pass. Derive a per-vertex value in the shader from the position and per-type uniforms.
- Branch Sway moves a vertex by its offset from the trunk (`foliage_wind.sh`, `get_foliage_type_branches`), a smooth
  field: a per-submesh or per-angle value tears a card off the twig it sits on.
- A plant's shadows go through `shadow_geometry_source::submit_own_shadow`: `shadow_own_draw` names the face and every
  face's frustum, so one selection serves every cascade of a light (`select_foliage_shadows`).
- A plant's mesh builds its LODs with `lod_options::preserve_area` (import option Preserve Area, set by
  `asset_actions::save_foliage_type`). Without it a canopy of leaf cards keeps every card, since LODs keep open edges.
  With it a level drops whole cards and grows the kept ones: vertex copies after the mesh's own vertices, which only the
  LOD index buffers reach.

Bodies:

- A draw picks the stamps that reach its plants (`apply_foliage_interaction`; a shadow draw only those within the Shadow
  Wind Distance, `apply_foliage_shadow_interaction`), and its cull packs each plant's bend into the record. The bend has
  two copies that change together: `foliage_interaction.cpp` and `foliage_cull_bend` in `foliage/foliage_cull.sh`.
- The velocity pass bends both frames alike, so a bend is not motion. A draw's key adds its stamps whatever their order,
  so a resting body keeps its shadows cached.
- The component's `bodies_bend_plants` and `plants_collide` turn bending and collision off (`lays_foliage_plants_over`,
  `resolve_foliage_collision_shapes`). What a type does is read through `get_foliage_type_interaction` and
  `get_foliage_type_collision` (`foliage_type.h`), which work Auto out from the type and its mesh; only a `none`
  shortcut reads `collision` itself.

Impostors (`foliage_impostor.h`, `foliage/vs_foliage_impostor.eshader`):

- With Impostor on, a level after the mesh LODs that draw above the Impostor Screen Size draws a quad, with a second for
  the trunk in the G-buffer (`get_foliage_impostor_indices`); below the Far Impostor Screen Size a far form follows
  (`foliage_lod_table::impostor_lod`, `far_impostor_lod`). While the bake is not current
  (`has_current_foliage_impostor`) the coarsest LOD draws instead.
- It writes the depth of the surface it shows, in the G-buffer and in shadow maps, and clips at the coverage its atlas's
  mips keep. The frames lie on an unfolded octahedron, mirrored by `foliage/foliage_impostor.sh`: change both.
- `foliage_impostor_baker` bakes in the frame's render phase, never during the update, where a bake draws with another
  view's state. The capture turns alpha clip and Discard nodes on (`u_card_capture_clip`); a dithered surface clips at
  half.
- The normal atlas holds depth in alpha (block compression keeps alpha best) and roughness in blue.
- A bake is current while its fingerprint matches (`get_foliage_impostor_source`): what changes a baked picture goes
  into it. A type whose atlas was kept as edited stays stale.

GPU cull (`foliage_gpu_cull.h`, `foliage/foliage_cull.sh`; `render_feature::gpu_foliage_culling`):

- The kernel repeats `select_foliage`'s rules per plant: change both. The CPU keeps the cell pass and sizes the runs of
  records (`plan_foliage_gpu_cull`). `foliage_cull_constants.h` owns the tables' layouts and the constants, mirrored by
  `foliage/foliage_cull_constants.sh`.
- The dispatches go into the drawing view itself, where bgfx runs them before its draws; a light's cull runs in its first
  face's view for every face.
- Each use in a frame takes its own buffers: bgfx applies a frame's buffer updates before any view, so two uses of one
  buffer would both see the last.
- A dispatch that cannot run leaves that view to the CPU path, which devices without indirect draws always take.
  `--gfx-disable draw_indirect` forces it for A/B checks: with occlusion off too, both draw the same plants up to float
  rounding at a boundary.
- The drawn count is read back only while a statistics view asks (`pipeline_stats::request_view_counts`): a readback
  makes the GPU wait.

Occlusion (`foliage/cs_foliage_occlusion.eshader`; `render_feature::foliage_occlusion`), in a camera run's GPU cull:

- The first pass lists the plants behind the last frame's farthest-depth pyramid; after the G-buffer's phases
  `finish_foliage_g_buffer` tests the list against this frame's, so a plant hidden wrongly is drawn in the same frame.
- The second pass's draws are twins of the first's, submitted with them into a later view with `BGFX_DISCARD_NONE`
  (`foliage_indirect_call::revealed_view`): replaying the submit path costs the main thread a whole pass again. The
  statistics count the twins as draws.
- A view culled for another camera tests that camera's own pyramid and has no second pass: its depth is not that camera's.
  `culling_view::max_depth_age` says how old it may be; a frozen view keeps one (`pipeline::hold_culling_depth`).
- The pyramid's, second cull's and twins' views are made when the first pass is submitted, so they run right after the
  G-buffer view and before any view made later.
- `--gfx-disable feature:foliage_occlusion` turns occlusion alone off for A/B checks.
- Tiled GPUs go without it (`avoids_tiled_gpus`): the twins' view splits the G-buffer pass, a store and reload of every
  target. Measure on a phone before turning it on there.

Far plants and GI:

- Trees reach GI as a canopy volume its rays pass through, not as instances or cards ([gi.md](gi.md), "Plants'
  canopies"): a change to a plant mesh's leaf cards or canopy box changes it.
- Past where they stop drawing, plants of types with Far Canopy (impostor types with leaf cards and a baked far colour)
  stand on as a shell of the terrain's own far patches (`foliage_far_canopy.h`), dithered in as the complement of the
  plants' LOD fade with the same `ign16x16` noise. So a type's Cull Screen Size or a component's Distance Scale can cut
  far plants without bare hills behind them.
- The GI canopy and the far canopy share their planning (`foliage_area.h`): a plan is keyed by its cells' content.
