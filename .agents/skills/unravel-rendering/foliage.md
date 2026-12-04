# Foliage reference

Plants drawn without an entity each: Foliage components (`engine/engine/foliage/ecs/`), their types and stores
(`engine/engine/foliage/`), the passes in `engine/engine/rendering/pipeline/deferred/pipeline_foliage.cpp` and the
shaders in `engine_data/data/shaders/foliage/`. The suite "foliage" checks the C++ and shader mirrors named here.

## Contracts

- Foliage (`engine/engine/foliage/`, `pipeline_foliage.cpp`) draws plants with the FOLIAGE variants of
  `vs_deferred_geom`, `vs_shadowmaps_packdepth` and every graph's own vertex shader: an instance is i_data0 = (the
  plant's index in its component's store, low 16 bits, its LOD dither, the high bits, the bend bodies give it), and
  the vertex shader reads the plant's 24 bytes and its
  cell's box from the store (`foliage/foliage_instance.sh`, a shader buffer at stage 7, the skinning palette's,
  which a plant's draw never binds). A change to the record layout changes `foliage_instance` in `foliage_store.h`
  and that file together. The CPU picks each plant's level and fade per view (`select_foliage`); its shadows go
  through `shadow_geometry_source::submit_own_shadow`, whose `shadow_own_draw` names the face and every face's
  frustum, so one selection serves every cascade of a light (`select_foliage_shadows`). A plant's mesh builds its
  LODs with `lod_options::preserve_area` (import option Preserve Area, set by `asset_actions::save_foliage_type`):
  LODs keep open edges where they are, and dropping pieces below a level's error is refused when it would empty a
  submesh, so a canopy of leaf cards (every vertex on an open edge) keeps every card without it. Preserve Area drops
  whole cards in a weighted random order and grows the kept ones to keep the area; the grown cards are vertex copies
  appended after the mesh's own vertices, which only the LOD index buffers reach. Branch Sway reads no per-vertex
  data: `foliage_wind.sh` moves a vertex by its offset from the trunk (`u_foliage_sway[1]`,
  `get_foliage_type_branches`) against a direction that turns with the clock, a smooth field, so a card and the twig
  it sits on move alike; a per-submesh or per-angle value would tear them apart. The FOLIAGE variants take no extra vertex inputs: a
  second stream, or more attributes of the main one, costs every plant's vertex fetch in every pass; derive a
  per-vertex value in the shader from the position and per-type uniforms instead. Bodies bend plants through the
  record: each draw picks the stamps that reach its plants (`apply_foliage_interaction`; a shadow draw only those
  within the Shadow Wind Distance, `apply_foliage_shadow_interaction`), and its cull works out each drawn plant's bend
  once (`foliage_interaction.cpp`, mirrored by `foliage_cull_bend` in `foliage/foliage_cull.sh`: change both) and
  packs it into i_data0.w (`pack_foliage_interaction_bend`, `foliage_instance_bend`). The velocity pass bends both
  frames alike, so a bend is not motion. A draw's key mixes its stamps whatever their order, so a resting body keeps
  its shadows cached.
- A Foliage Type with Impostor on draws its far plants as one quad each (`foliage/vs_foliage_impostor.eshader`,
  `fs_foliage_impostor.eshader`): a level after the mesh LODs that draw above its Impostor Screen Size, the finer
  ones below it left out (`foliage_lod_table::impostor_lod`), drawn only while the type's bake is current
  (`has_current_foliage_impostor`), else the coarsest LOD. It writes the depth of the surface it shows, in the
  G-buffer and in shadow maps, and clips at the coverage its atlas's mips keep. The frames are a
  grid over an unfolded octahedron (`foliage_impostor.h`, mirrored by `foliage/foliage_impostor.sh`: change both).
  The editor bakes them (`foliage_impostor_baker`, in the frame's render phase: a bake recorded during the update
  drew with another view's state) through `deferred::bake_impostor`, which draws the mesh with the card-capture
  program (`u_card_capture_clip` turns the alpha clip and Discard nodes on; a dithered surface clips at half) into
  a G-buffer atlas, converts it to three RGBA8 atlases and reads them back; the atlases are generated textures beside
  the type. The normal atlas holds depth in alpha (block compression keeps alpha best) and roughness in blue. A bake
  is current while `get_foliage_impostor_source` (XXH3 over the mesh and material uids, the frame settings and the
  mesh's bounds) matches the fingerprint the bake recorded; a type whose atlas was kept as edited stays stale.
- Foliage culls on the GPU where `render_feature::gpu_foliage_culling` is available (`foliage_gpu_cull.h`): the CPU
  keeps the cell pass and lays out one run of records a (face, type, level) sized from the cells' per-type counts
  and the levels each cell can reach between its nearest and farthest point (`plan_foliage_gpu_cull`),
  `foliage/foliage_cull.sh` (in `cs_foliage_cull.eshader`) repeats select_foliage's per-plant rules (thinning,
  distance, LOD with transitions, fade-out, frustum; shadows: one level plus the bias, nested faces) and appends
  records, and
  `cs_foliage_draw_args.eshader` writes one indirect draw a run and submesh. The tables' layouts and the kernels'
  constants have one owner, `foliage_cull_constants.h`, mirrored by `foliage/foliage_cull_constants.sh` (the foliage
  suite checks both ways). The draws bind their run as instance data (`setInstanceDataBuffer` of the records
  buffer), so the FOLIAGE vertex variants are the CPU path's. The dispatches go into the drawing view itself (bgfx
  runs a view's dispatches before its draws); a shadow light's cull runs in its first face's view for every face.
  CPU-side tables come from a per-frame buffer pool: bgfx applies a frame's buffer updates before any view, so two
  uses of one buffer would both see the last. A dispatch that cannot run leaves that view to the CPU. Devices
  without indirect draws (phones on Vulkan without multi-draw indirect, WebGL 2) keep the CPU path, and
  `--gfx-disable draw_indirect` forces it for A/B checks: the plants drawn match the CPU path's up to float rounding
  at a boundary, once occlusion is off too (it draws fewer). The drawn count is read back only while a statistics
  view asks (`request_foliage_gpu_counts`): a readback makes the GPU wait.
- A camera run's GPU cull also tests occlusion where `render_feature::foliage_occlusion` is available
  (`foliage/cs_foliage_occlusion.eshader`; the per-plant test both kernels share is `foliage/foliage_cull.sh`): the
  first pass hides plants behind the farthest-depth pyramid of the view's last frame (`hiz_pass` with
  `run_params::farthest`, kept in the render view as "FOLIAGE_OCCLUSION" with the matrix its depth was drawn with) and
  lists them; after the G-buffer's phases `finish_foliage_g_buffer` builds this frame's pyramid and tests the list
  again, into a second half of the counters, records and arguments (`foliage_gpu_cull_layout`). The second pass's
  draws are twins of the first's (`foliage_indirect_call::revealed_view`), submitted with `BGFX_DISCARD_NONE` so bgfx
  keeps their bindings and uniforms; replaying the submit path for them costs the main thread as much as the first
  pass. The pyramid's views, the second cull's and the twins' are made when the first pass is submitted, so they run
  right after the G-buffer view and before any view made later. A plant the first pass hides wrongly is drawn by the
  second in the same frame. The statistics count the twins as draws. `--gfx-disable feature:foliage_occlusion` turns
  occlusion alone off for A/B checks. The test reads the plant's bounds, so a material moving vertices past them
  (World Position Offset) can be hidden at an occluder's edge as at the screen's. Phones go without it
  (`render_feature_requirements::avoids_tiled_gpus`): the twins' view splits the G-buffer pass, which a tiled GPU
  pays a store and reload of every target for; measure on a phone before turning it on there.
- Trees reach GI as a canopy volume its rays pass through, not as instances or cards (gi.md, "Plants' canopies";
  `foliage_gi_canopy.h`): a change to a plant mesh's leaf cards or canopy box changes it.
- Past where they stop drawing, plants of types with Far Canopy (impostor types with leaf cards and the far colour their
  impostor bake records) stand on as the far canopy (`foliage_far_canopy.h`, render_feature::foliage_far_canopy): a
  camera's map (1024 x 1024 texels of 8 m) splatted from the stores, and a shell of the terrain's own far patches
  (vs_terrain's far_canopy variant + fs_foliage_far_canopy) lifted by the crowns and dithered in as the complement of
  the plants' own LOD fade (same ign16x16 noise). So a type's Cull Screen Size or a component's Distance Scale can cut
  far plants without bare hills behind them. The GI canopy and the far canopy share their planning (`foliage_area.h`:
  sources, held boxes, plans keyed by the planned cells' content).
- Bodies lay a component's plants over only while its `bodies_bend_plants` is on, and its plants collide only while
  `plants_collide` is on (the draw gets no stamps, `resolve_collision_shapes` no shape; `lays_foliage_plants_over`
  answers both the system and the Inspector). A type's Interaction and Collision are read through
  `get_foliage_type_interaction` and `get_foliage_type_collision` (`foliage_type.h`), which work Auto out at run time
  from the type's Wind Bend and materials and its mesh's leaf cards, trunk and height (`foliage_plant_measures`; the
  project audit fills them from its mesh facts). A reader that needs what a type does goes through them; only a
  `none` shortcut reads `collision` itself.
