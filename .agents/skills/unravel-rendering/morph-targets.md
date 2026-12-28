# Morphed models

How a model with active morph weights is deformed, drawn, bounded and picked: `engine/engine/rendering/morph_deformer.h`,
`engine/engine/rendering/morph_targets.h`.

- The pass looks only at the models `model_system`'s before-render walk picked (`model_component::needs_morph_deform`:
  the mesh has morph targets, or the draws still read streams), so a scene without them pays nothing. A new reason to
  deform a model goes into that predicate.
- A morphed model draws from deform streams, made once a frame per scene after `model_system`: stream 0 its deformed
  position and basis, stream 1 its mesh under the rest layout, and in the velocity pass stream 2 last frame's positions
  as `a_texcoord7`, for the `morph` variants of `vs_velocity` and of a graph material's velocity variants
  (`deferred::get_model_velocity_program`, `begin_model_offset_velocity_program`).
- Only the first LOD's mesh deforms. A draw of another LOD mesh binds no streams, so a program that reads `a_texcoord7`
  must not draw it (`morph_deform_binding::deforms`).
- Every model draw gets the streams through `model_component::get_submit_extras`; a new draw path that builds its own
  extras draws the rest shape.
- Batches bind only the mesh buffer, so morphed models leave static, skinned and shadow batching.
- A model no view drew last frame (`was_used_last_frame`) is not deformed. It takes its shape the frame it enters a
  camera's frustum (`model_system::is_in_any_view`), with no motion of its own, and a frame late when only a shadow sees
  it.
- A mesh past `MAX_EXACT_FLOAT_INTEGER` deltas, slots or vertices deforms on the CPU even with compute: the compute
  shaders read their counts from float uniforms.
- Vertex pulling (the editor's selection wireframe) reads positions from stage 2: the deform stream when a shader can
  read it (`deforms_readable`: compute wrote it), else the mesh's own buffer. The CPU path's streams have no shader view.
- A mesh's bounds hold each morph target alone at weight 1. While weights are active a model's world bounds grow by
  `get_morph_bounds_padding` and its submeshes are culled by that box alone (`get_submit_extras` withholds the proxies),
  as for World Position Offset.
- The editor's raycasts (`scene_raycast.cpp`) test the morphed positions through `apply_morph_position_deltas`, the CPU
  deform's own sums.

Verify: suites "morph targets", "morph deform", "render culling", "instanced draws".
