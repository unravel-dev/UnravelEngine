# Morphed models

How a model with active morph weights is deformed, drawn, bounded and picked: `engine/engine/rendering/morph_deformer.h`
(which models, when), `engine/engine/rendering/morph_deform_streams.h` (their streams, by mesh),
`engine/engine/rendering/morph_deform_plan.h` (the tables the shader reads) and
`engine/engine/rendering/morph_deform_dispatcher.h` (the dispatches),
`engine/engine/rendering/morph_targets.h` (the targets and the CPU deform).

- The pass looks only at the models `model_system`'s before-render walk picked: those whose weights move their mesh or
  whose draws still read streams (`model_component::needs_morph_deform`), and that a view drew last frame or a camera
  sees now. A model at rest costs nothing here and keeps batching. A new reason to deform a model goes into that predicate.
- A morphed model draws from deform streams, made once a frame per scene after `model_system`: stream 0 its deformed
  position and basis, stream 1 its mesh under the rest layout, and in the velocity pass stream 2 last frame's positions
  as `a_texcoord7`, for the `morph` variants of `vs_velocity` and of a graph material's velocity variants
  (`deferred::get_model_velocity_program`, `begin_model_offset_velocity_program`).
- The streams of the models of one mesh lie side by side in shared buffers (pages): a `morph_stream` is a buffer and a first
  vertex, code that reads one adds the vertex, and two are the same only when both match. A new page takes the mesh's rest
  vertices once, for all its streams.
- One dispatch writes all the models of a page (`cs_morph_deform.eshader`): its groups go over the vertices some target
  moves along x and over the models along y. A vertex lists its own deltas (`morph_deform_plan::make_delta_table`), so a
  thread writes one vertex and needs no atomics, sums or clear. Do not turn it into a pass over the deltas that adds into
  shared sums: the atomic adds cost far more than the deltas of targets at rest that a vertex steps over.
- What differs between models is in the table of models (the first vertex of the stream, a weight for each target), what
  differs between meshes in the uniform `u_morph_step` and the bound buffers. A new value of a model goes into that table,
  in the plan, the shader and `plan_player` of suite "morph deform plan". The sizes both sides use are in
  `engine_data/data/shaders/morph/morph_common.sh` and `morph_deform_plan`; the suite compares them by name.
- Only the first LOD's mesh deforms. A draw of another LOD mesh binds no streams, so a program that reads `a_texcoord7`
  must not draw it (`morph_deform_binding::deforms`).
- Every model draw gets the streams through `model_component::get_submit_extras`; a new draw path that builds its own
  extras draws the rest shape.
- Batches bind only the mesh buffer, so morphed models leave static, skinned and shadow batching.
- A model no view drew last frame (`was_used_last_frame`) is not deformed. It takes its shape the frame it enters a
  camera's frustum, with no motion of its own, and a frame late when only a shadow sees it.
- A mesh with more vertices than one axis of a dispatch covers, or more deltas than its table holds
  (`morph_deform_plan::fits`), deforms on the CPU even with compute.
- Vertex pulling (the editor's selection wireframe) reads positions from stage 2: the deform stream when a shader can
  read it (`deforms_readable`: compute wrote it), else the mesh's own buffer. The CPU path's streams have no shader view.
- A mesh's bounds hold each morph target alone at weight 1. While weights are active a model's world bounds grow by
  `get_morph_bounds_padding` and its submeshes are culled by that box alone (`get_submit_extras` withholds the proxies),
  as for World Position Offset.
- The editor's raycasts (`scene_raycast.cpp`) test the morphed positions through `apply_morph_position_deltas`, the CPU
  deform's own sums.

Verify: suites "morph targets", "morph deform", "morph deform plan", "render culling", "instanced draws"; for a shader also
"eshader files" and "render feature shaders".
