# See-through surfaces: Blend Modes, dither and their GI

The Surface Output's Blend Mode in the compiler, the pipeline and the forward shader. What each mode looks like to an
author: `editor_data/data/mcp/skills/material-graphs.md` (`blend_mode`). Particles:
[particle-materials.md](particle-materials.md).

## Blend Modes

- Opaque and Dithered draw in the G-buffer; Translucent, Premultiplied, Additive and Modulate draw in the translucency
  pass after the lighting (`fs_material_graph_forward.sh` with `mg_forward.sh`), sorted with the particles by Sort
  Priority then distance (`is_drawn_before`). They occlude nothing for the GI, and a forward surface casts a shadow only
  with Cast Shadow Dithered.
- The Blend Mode row and the Material Graph window set the mode through `apply_material_graph_blend_mode`: a see-through
  mode links an unlinked Opacity to the alpha of what feeds Base Color (the Standard graph's `albedo.out.a`), so the
  color's alpha, an instance's included, is the Opacity; Opaque removes that link again unless an Opacity Mask Clip
  masks by it. A linked Opacity makes an Opaque surface masked, and a masked surface draws its own shadow program
  (`draws_own_shadow`) in every shadow pass.
- A Dithered surface's Opacity and an Opaque surface's Fade draw exactly that share of the pixels (`mg_is_dithered_out`
  in `mg_gbuffer.sh`: alpha <= dither, the dither spread evenly over 0 to 1), as the shadow caster's dither does: 0.1
  draws a tenth, Translucent's coverage in linear light. A masked surface's Opacity Mask Clip is a threshold with a
  dither band instead.
- A forward graph's own textures get the stages the engine leaves, one fewer per scene read
  (`get_material_graph_max_textures`, `get_forward_scene_texture_stages`). `mg_forward.sh`'s stage defines, those two
  functions and the "material graphs" suite's stage checks change together.

## GI on forward surfaces

- A lit graph whose textures and scene reads fit `MATERIAL_GRAPH_MAX_FORWARD_GI_TEXTURES` also compiles "gi" / "oit_gi"
  (`FORWARD_GI`), which read the radiance cache's indirection and per-probe L1 SH on the two stages above them. The
  deferred pipeline draws them only when its GI updated the cache this frame (`pipeline::get_forward_gi_cache`), and the
  models mark the cache cells around them (`deferred::collect_translucent_gi_points`).
- The cache's SH pass (`cs_gi_rc_sh`) starts with a full pass in the first frame such a surface, with marked points or
  without, or a GI-lit particle emitter (skill `unravel-rendering`) reads it, then runs over the traced probes every
  frame until the cache is released. A scene without readers never runs it.

## GI Reflections

- The Surface Output's `gi_reflections` setting is opt in: a graph with the "gi" variant then also compiles "gi_layer"
  (`FORWARD_GI_LAYER`: G-buffer target 1's layout with the facing, 1 front and 0 back, in place of the metallic,
  discarding behind the opaque depth) and "gi_reflect" / "oit_gi_reflect" (`FORWARD_GI_REFLECTIONS`: the traced result
  on the reflection probe's stage, in place of the probe).
- `deferred::run_gi_reflection_layer` draws the layer after the opaque GI reflections, and
  `gi_reflection_pass::run_front_layer` traces it with the reflection shaders' "front" variants over the layer's screen
  box plus a margin. Models under `gi_reflection_layer_min_pixels` in view skip the layer: a trace costs the latency of
  its longest rays however few pixels it has. Without a larger one nothing draws or traces, and the targets are
  released. `gi_project_settings::translucent_reflections` switches the layer off for a project.
- A fragment uses the result only inside the region written this frame (`u_fwd_gi_region`), where its facing matches the
  layer's and its camera distance does within 1 %.
- While the GI owns the view's reflections an opted-in surface always draws "gi_reflect", never the sky-only probe:
  untraced fragments, small models and a project with the layer off take the radiance cache's lobe.

## Verify

- Suites "translucency" and "material graphs"; "eshader files" after editing a `material_graph/*.sh` include.
