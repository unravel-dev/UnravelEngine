# Reflection layers, indirect occlusion and probe bakes

What the indirect pass composes (`pbr_indirect` in `fs_pbr_lighting.sh`, helpers in `lighting.sh`) and how reflection
probes are baked (`reflection_probe_system`).

## Indirect occlusion contract

Each indirect term takes only the occlusion it has not resolved itself.

- `PBUFFER` holds the untraced layer (probes, then the GI rough tier) unoccluded: rgb premultiplied, alpha the union
  coverage (blend `ONE, INV_SRC_ALPHA`); the uncovered rest is the environment SH (`CompleteProbeLayer`).
- `RBUFFER` holds the traced layers (GI reflection hits, then SSR), cleared to (0,0,0,1) and blended with alpha
  `ZERO, INV_SRC_ALPHA`, so alpha is the share left to the probe layer.
- The indirect pass composes `SO.traced * RBUFFER.rgb + RBUFFER.a * SO.untraced * completed PBUFFER`
  (`ComposeIndirectSpecular`).
- A new traced layer blends into `RBUFFER` the same way; a new untraced source goes into `PBUFFER` with the union alpha.
- While volumes fade the GI in (`effect_weights::gi` below 1), both layers hold a mix: `fade_traced_reflections` moves
  `RBUFFER` toward its clear, `fade_in_rough_reflections` mixes the GI rough tier over the probes in `PBUFFER`, and the local
  probes stay in use until the GI is all there is (`gi_reflections_replace_probes`).
  Neither buffer ever holds occlusion.
- Specular occlusion is GTSO (`SpecularOcclusionGTSO`, the table of `specular_occlusion_lut`; suite "specular
  occlusion") with the multi-bounce fit on F0 (`ComputeIndirectSpecularOcclusion`).
- Diffuse: the SH takes material x screen AO over the visibility cone (`eval_irradiance_sh_cone`); the GI resolve takes
  both; SSIL takes the material AO only. Multi-bounce applies once, to the combined visibility (`MultiBounceAOGain`).
- Direct light takes no AO.
- Screen AO is GTAO or ASSAO, never both (`run_screen_ao_pass`), read through `get_screen_ao_inputs`, and never written
  into the G-buffer. Its radius is the artist's setting: no other system derives or clamps it.

## Reflection probe bakes

- A probe face is a whole nested run of the pipeline, dozens of render passes, and a frame has a limited number of
  views (`render_pass` flushes the frame part-way when it runs out). A face starts only while the frame has render
  passes left for one (`render_pass::get_passes_left`). One whose lights found none left for their shadow maps ends the
  view's bakes, and a later frame renders it again.
- `reflection_probe_system::bake_due_probes` drives every bake: probes without a capture first, then whole bakes, then
  refreshes. The faces come from one budget every camera of the frame spends (`probe_face_budget`,
  `graphics.reflection_probe_faces_per_frame`).
- A view on the engine's defaults (thumbnails, the graph preview: `run_params::shares_probe_face_budget` off) bakes its
  probes whole within that room, so its picture has resolved reflections.
- A Static Only probe captures from `reflection_probe::get_world_capture_offset`, and its shape and influence stay at the
  centre. A bake holds the point its first face took for all six (`hold_bake_offset`). What draws a capture subtracts `reflection_probe_component::get_captured_offset` (the point the cubemap it holds
  was taken from) from the point the ray meets the shape at: the probe layer (`u_capture.yzw`), the indirect pass that
  samples a lone sphere probe itself (`u_probe_capture_offset`) and the translucency pass (`u_fwd_probe[3]`).
- Where the GI reflections own a view, only Environment probes are baked and drawn there (`is_used_in_view`). A probe
  some view left out and none used is set aside as if disabled ("Not used" in the inspector) and bakes whole when a view
  uses it again.
- A face renders into a target borrowed for its run and held until its copy into the capture cube is recorded. The
  capture cube is the transient of the probe's own view, whose run is the bake cycle (`release_capture_cube` ends it
  after the prefilter), one frame or several. Probes that bake whole in one frame share one capture cube.

Verify: suites "specular occlusion", "reflection probe bakes".
