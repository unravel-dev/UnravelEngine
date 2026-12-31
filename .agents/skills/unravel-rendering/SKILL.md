---
name: unravel-rendering
description: >-
  UnravelEngine rendering on bgfx: the deferred pipeline, render passes, .eshader shaders, render targets,
  shadows, post-processing volumes, GPU feature support, WebGL 2 / WebGPU limits and GI. Use when adding or
  changing a pass or shader, fixing a visual bug, a black or backend-only image or a shader compile error,
  working on draw calls or GPU cost, or touching engine/core/graphics.
---

# Unravel rendering

The renderer on bgfx: the deferred pipeline and its passes (`engine/engine/rendering/pipeline/`), the graphics
layer over bgfx (`engine/core/graphics/`), the engine and editor shaders (`engine_data/data/shaders/`,
`editor_data/data/shaders/`), shadows, particle drawing, GPU feature support and GI. Material graphs and `.mat`
files: skill `unravel-materials`. Builds and test runs: `unravel-build-verify`. Measuring GPU cost and A/B
protocol: `unravel-debugging`.

## Gotchas

Backends (OpenGL breaks first; the other backends hide these):

- Create a pass's uniforms (`uniforms_cache::cache_uniforms`) before its `gpu_program`. OpenGL wires a program
  only from uniforms registered before it links, and bgfx dedupes programs by shader pair, so a relink cannot
  repair it. Tell: "User defined uniform '...' is not found" in the log; samplers then sit on unit 0.
- An image (`IMAGE*`) never shares its name with a sampler uniform of any program (`i_*` or `*_out` names): the
  GL backend rebinds every registered uniform a program declares, so the image lands on that sampler's stage
  (unit 0 if never set) and reads or writes another texture, often in a different pass.
- Images bind at stages 0-7 (OpenGL has eight image units; a higher stage compiles and fails at runtime).
  Samplers and buffers may sit higher; stages are unique across a dispatch's images, samplers and buffers.
- A shader's image declaration and its `bgfx::setImage` access agree: `_RW` ReadWrite, `_RO` Read, `_WO` Write.
  D3D11 binds Read as a shader resource view, so a `_RW` slot bound Read reads zeros with no error. After
  changing a declaration, grep every `setImage` of that stage.
- 3D images bind with plain `bgfx::setImage`, without a layer range: with one, the GL backend binds a single slice
  of a one-mip volume and stores to the other slices are undefined (NVIDIA hides it; test another driver).
- Never sample a texture attached to the bound frame buffer: D3D11 unbinds the view silently and every read
  returns 0 (why the velocity pass has a color-only `VELOCITY_FBO_CAMERA`).
- Camera depth is reversed (near 1, far 0), clip depth is 0..1 and a target's first row is the top on every backend, so
  nothing branches on OpenGL for them. Use the helpers (`gfx::depth_test_nearer`, `isFarDepth`, `isDepthNearer`,
  `DEPTH_NEAR` / `DEPTH_FAR`), never raw LESS / GREATER, 0.0 / 1.0 or min / max on camera depth (suite "depth
  convention"). Shadow maps and GI card captures keep standard depth.
- Camera passes draw around the camera: what a pass uploads or multiplies is an offset from the view origin
  (`gfx::set_view_origin`, `mulWorldOffset`), and code that needs an absolute position adds the origin back
  (`viewOffsetToWorld`). Read [depth-and-view-origin.md](depth-and-view-origin.md) before writing a depth test, a depth
  tolerance, an overlay or a matrix.
- `gfx::render_pass::bind()` and `clear()` call `bgfx::touch`, which discards every uniform, texture, state and
  buffer set since the last submit: bind or clear the pass first, then set per-draw state. This holds for a pass of
  another view bound in the middle of a submission too: the uniforms set before it go to that later view, and the
  draws read whatever an earlier pass left.
- A bgfx view runs its blits, then all its compute dispatches, then its draws; `bgfx::update` of a dynamic buffer
  lands at frame start for every view. Work that must interleave takes separate views, and per-view CPU data
  takes a buffer per view.
- The last argument of `bgfx::submit` / `gfx::dispatch` is a `BGFX_DISCARD_*` mask: `true` compiles as
  `BGFX_DISCARD_BINDINGS`.
- `bgfx::makeRef` without a release callback needs the memory alive for the frame or two the render thread reads
  it; data an owner may free sooner goes through `gfx::eviction::backing_buffer` and the backing constructors of
  `vertex_buffer` / `index_buffer`. bgfx frees memory from `bgfx::alloc`, `copy` or `makeRef` only through the call
  it is handed to, so code given such memory always passes it on: a path that skips the create leaks it.
- A shader that samples a texture by UV with hardware mip selection binds it with `gfx::texture_read::any_level`
  (graph materials do, `graph_material_programs.cpp`): an evicted texture then binds the mips it keeps on the GPU
  and the draw never allocates. Any other read is `full` and, on the graphics API thread, brings the texture
  back to full size at once; other threads bind the copy there is, live until the end of the frame being built.
  `texture::info` always describes the full texture.
- `is_valid()` on a texture or buffer stays true while paging holds it without a GPU copy (`has_gpu_copy()`
  says whether the copy exists): code that skips a draw on `!is_valid()` still reads it, and the read brings it
  back. A draw whose program samples a texture binds one or is not submitted: bgfx's Vulkan backend leaves an
  unbound sampler's descriptor unwritten, and NVIDIA loses the device on it.
- A new load site of a GPU resource asks `gfx::eviction::admit_allocation` first ([gpu-paging.md](gpu-paging.md)).
- A readback is `bgfx::blit` into a `BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK` texture in a later view, then
  `bgfx::read`; every read drains the GPU on desktop backends, a buffer's (`gfx::readBuffer`) too, so none runs every
  frame. What the GPU counts is shown by printing it on the GPU (`shader_print`, `gpu_frame_counts`), never by reading it.
- D3D12 creates a resource per texture update (batch into boxed region updates) and compiles pipelines at first
  use (cache dir: `gfx::set_cache_directory`, set in `renderer.cpp`). Vulkan stages uploads in 32 MB a frame.
- bgfx has no frame buffer without attachments (asserts), pixel-shader UAVs only from D3D11 feature level 11.1,
  and image atomics only as `imageAtomicAdd` (`bgfx_compute.sh`); other atomics go on buffers.
- An attribute in two vertex streams of one draw comes from the first stream on D3D11 and D3D12 and from the last
  on Vulkan and OpenGL. A second buffer that repeats attributes binds under a layout that skips them
  (`VertexLayout::skip`, the layout argument of `bgfx::setVertexBuffer`). `--gfx-check-vertex-streams` checks
  multi-stream draws, compute-written vertex buffers and CPU-updated ones on the device and logs the result.
- A model with active morph weights draws from deform streams that `model_component::get_submit_extras` hands out,
  leaves every batch and grows its bounds. A new draw, velocity, shadow or picking path for models:
  [morph-targets.md](morph-targets.md).
- A compute shader reads or writes a vertex buffer through `BUFFER_RAW_*` and `rawLoad*` / `rawStore*`: on D3D bgfx gives
  a vertex buffer only a float4 typed view, a 32-bit index buffer only a uint one (a table of four-word rows: `Load4`
  there, `uvec4` elsewhere, `SdfLoadTableRow`). bgfx updates no `BGFX_BUFFER_COMPUTE_WRITE` buffer from the CPU.

Pipeline, targets and draws:

- Feature code decides from `gfx::get_device_caps()`, never `bgfx::getCaps()`: a `--gfx-disable` mask reaches only
  the snapshot. Details: [gpu-features.md](gpu-features.md).
- A target that lives for one run is transient (`tex_acquire_transient`, `fbo_acquire_transient`): it is borrowed from the
  pool every view shares and goes back when the run ends. Its contents start undefined, often another view's image that
  looks almost right: the pass that borrows it writes or clears every texel it later reads, and nothing reads it after
  the run. Work that spans runs borrows for its own span.
- Only what a later frame or the editor reads is kept (`tex_acquire`): histories, the output, a probe's prefiltered
  cubemap, and the output's depth when the view asks for one (`run_params::needs_output_depth`). What draws over a
  view's image after its run (gizmos, the grid, debug shapes, overlays) asks for it; a size read after the run comes from
  `pipeline::get_render_size`, not from a target.
- A transient result another pass looks up by name is published for the run (`tex_publish`); its absence in a
  later run is the signal, so it needs no `tex_remove`. A transient and a kept entry never share a name.
- Cameras write the Render Textures they target; in play `video_system` copies a Video Player's new picture (skill
  `unravel-assets`) into its Target before the cameras run (blit pass, `decode_srgb`), clearing them at play end.
- Every caller of a kept `render_view` key passes the same `texture_desc` and `auto_collect`, or the texture is
  rebuilt on every call. Owners purge their views (`camera_component`, `reflection_probe_component` call
  `release_unused`); a kept target whose absence its reader cannot detect takes `auto_collect = false`.
- G-buffer reads go through the `DecodeGBuffer*` functions and structs of `lighting.sh` (Texel / Lod variants,
  `ConstructGBuffer`), never raw fetches of the G-buffer targets. The normal target is created point-sampled: averaged
  octahedral normals flip near -z (black specks in a denoiser that rejects by normal), so no bind overrides its filter
  and a pass that needs a mean decodes the texels first.
- The velocity buffer is the layout `velocity_encoding.sh` states (RG total uv motion, B object-only motion in
  pixels, A last frame's view depth). Consumers get it through their run params (a valid texture is the
  enable), classify object motion from B, and never rebuild camera motion from their own matrices.
- A draw into the G-buffer sets its state with `set_g_buffer_state`, or hands `g_buffer_stencil_` to the class that sets the
  state (the terrain renderer): the Surface Overdraw and Surface Layers views count its pixels in the stencil of the scene's depth, which has one
  only while such a view is on (`counts_surface_overdraw`).
- The G-buffer and velocity mains are shared (`vs_deferred_geom.sh`, `vs_velocity.sh`) and must raster the same
  position for the velocity pass's EQUAL depth test: change both or neither. Movers stay in the shared batches, which
  carry their previous transforms for the velocity pass (`submit_batched_velocity`).
- A reduced-resolution pass reads the full-resolution G-buffer point-sampled, depth and normal from one source
  pixel; a linear fetch averages normals and depths across edges.
- A pass submits a fixed set of views every frame (touched empty when idle): bgfx reports a view's GPU time by
  view id from an older frame, so a changing layout shifts every later row.
- `math::vec3` is 16 bytes (`GLM_FORCE_DEFAULT_ALIGNED_GENTYPES`): hashing or copying it with `sizeof` takes the
  padding (a "changed" detector then fires every frame). Hash the components; GPU records use `float[3]`.
- The engine is left-handed: view-space z is positive into the screen (`computeViewSpacePosition`,
  `screenSpaceToViewSpaceDepth`), materials cull CCW, so a front face winds clockwise on screen. A debug
  primitive takes its cull state from that rule and is checked from both sides.
- A fade or confidence built from view-space dot products normalizes its vectors first.
- A camera's screen points (`world_to_viewport`, `viewport_to_ray`, `viewport_to_world`) are pixels of its own
  viewport, (0, 0) at the top left to `get_viewport_size()`; the camera does not know where a host shows it. A
  pass that draws into a target of another size (a render scale, a preset's pixels) scales by the target's size
  over the viewport's (`debug_label_target_point` in `debug_draw_renderer.cpp`). The editor maps its window to a
  camera through `viewport_image` (skill `unravel-editor-panel`).
- A temporal accumulator's composite shows the running mean; it never mixes the current frame back in by the
  history count.
- A light's position and axes come from `light_component::get_light_frame(global)`: it shines along the frame's +z,
  its source lies along +y. Every reader (lighting, shadows, fog, the GPU light list, the sun, culling, the editor's
  gizmo) goes through it. Never `reset_scale()` a light's transform: the decomposition keeps a mirror as negative
  scale, and resetting it turns the light around.
- A reader of lights takes a light through `limit_light` and `light::fade_for_camera` (its Max Draw Distance) before it
  tests the intensity, its color from `light_component::get_linear_color` (the temperature is in it), and mixes its
  shadow toward 1 by `shadow_params.strength`; cloud shadows are not the light's own and stay whole. What every view of
  a frame shares (a point light's shadow map, the GI's light list, a probe capture) never drops a light for one camera's
  distance: a pipeline step fades from `run_context::get_light_viewer`, which a probe capture has none of.
- A run has two cameras (`culling_view.h`): `run_context::culling` decides what is drawn (frustum, layers, levels of
  detail, draw distances, what is hidden, the sun's cascades and everything inside a shadow map), `render_cam` draws it.
  They are one object unless a view culls for another camera (the Scene view's Cull With). A new step asks
  `run.sees(sphere)` or `run.culling.cam` for anything it leaves out, and `render_cam` for anything it shades or projects.
- Shadow biases are in texels (`light.h`).
- A light has a `shadowmap_generator` only once a view draws its shadow. `deferred::gather_shadow_lights` alone makes
  them and frees those of a light that casts none; `light_component::set_light` frees those the new settings do not fit,
  since a light out of view updates nothing. A reader takes `light_component::find_shadow_map()`,
  null for "no shadow", and keeps the pointer for the run at most. The uniforms, programs and caster lists are one set
  for all lights (`shadow_resources`, made by `rendering_system`), its uniforms before any pipeline links a program; a
  pass that reads shadows registers none of its own. A generator sets only the uniforms its kind of light's shaders read.
- Sun shadow edges never move while the camera moves or turns: cascades keep their texel size and snap in whole texels,
  the crops are placed around the camera's view and never from the scene's boxes, and a caster's dither reads
  `viewIgn16x16`, never its pixel. Cascade placement and caster culling, dithered casters and the terrains' sun shadow
  map: [sun-shadows.md](sun-shadows.md).
- Terrain levels of detail are chosen by error (`terrain_renderer::select`): each node bakes how far its ground drawn at
  each coarser level lies from level 0 (`terrain_tile::node_errors`), and a view's allowance (`get_view_error_allowance`)
  turns that into crack-free reaches: code that selects patches passes it. The triangle split, the level filter and the
  morph (`terrain.sh`, `TERRAIN_MORPH_SHARE`) are what the baked errors and the "terrain" suite's crack checks assume.
- The World Normal debug view writes the normal unremapped: surfaces facing -x, -y or -z read black.
- Particles are evaluated in closed form twice, on the CPU (`particle_eval.h`) and on the GPU (`particle_common.sh`): change
  both. Records, forces, collisions, bounds and GI light: [particles.md](particles.md).
- Lines and Trails have no mesh and no model: a pass that walks models draws them only through `draw_dynamic_renderers`.
  Their geometry, draws and shadows: [lines-and-trails.md](lines-and-trails.md).
- A transient vertex or index buffer lives for one `gfx::frame`, and a frame can be submitted between two runs: a copy kept
  across runs records `gfx::get_render_frame()` and is made again when the number moved.
- Foliage (`engine/engine/foliage/`, `pipeline_foliage.cpp`): plants drawn from a store's records, their wind and
  bends, impostors, GPU cull and occlusion, GI canopy and far canopy. Their contracts (the record layout, the C++
  and shader mirrors that change together, the A/B switches) are in [foliage.md](foliage.md).

- Clusters (`engine/engine/rendering/clusters/`, `cluster_pass`; `graphics.cluster_rendering`, off by default) draw large
  static submeshes in the G-buffer and the velocity pass of a camera run, and in the shadow maps of every run
  (`shadow_cluster_draws`). Compute writes an index buffer over the mesh's own
  vertices, and the batches' own programs draw it indirectly, so a material needs nothing for it. What
  `draws_from_clusters` refuses, and the mask pass, the G-buffer of probe captures and thumbnails, draw LODs. Both paths
  keep their error under a third of a pixel of a view 1080 high (`lod_screen_sizes.h`); a project may allow
  clusters more, up to a pixel (`graphics.cluster_pixel_error`).
- The index buffer the clusters are written to has a largest size. A view that may need more first counts what each of
  `cluster_coarsening_steps` error allowances would draw and takes the least that fits (`cluster_draw_list::fill`,
  `cs_cluster_coarsen.eshader`), so it gets coarser and no mesh goes missing; the stats show how far the error was raised.
- A cluster's error covers what its triangles move, not what they cover: loose pieces, as leaves, would vanish one by one within
  it. `raise_thinned_errors` (`cluster_mesh.cpp`) raises the error of a group that lost too much of its area at full detail.
- What `build_cluster_mesh` builds is kept beside the compiled mesh (`get_cluster_mesh_file`): a change of the builder
  raises `cluster_file_version`. The editor writes the file when a view first asks for the clusters; a deploy of a profile
  with clusters on brings it in step (`editor/core/deploy/mesh_clusters.h`) and ships it. A game builds clusters only for a
  mesh made at run time: a model shipped without its file keeps its levels of detail, with a warning.
- A shadow map picks its clusters by its own texels (`SHADOW_CLUSTER_ALLOWED_TEXELS`), never by the camera: a map kept by
  the caching would otherwise hold what another camera position asked for.
- The buffers compute writes for clusters (`cluster_draw_buffers`) belong to the `cluster_store` and every view writes them
  again, a shadow map too: nothing reads them after its draws, or a camera's after its run. `cluster_draw_writer` fills
  them, `gpu_frame_counts` adds up their counters while someone asks. Triangles past their room (`cluster_most_triangles`) are
  missing from the image and counted as lost.
- A cluster is drawn where its own group's error does not show and its coarser group's does: every cluster of a group
  has to come to the same answer, so both tests are one expression over the same numbers, in `cluster_view` and in
  `clusters.sh` alike. Any other test ([occlusion](occlusion-culling.md)) applies to a cluster's own bounds only after that choice, never to one of
  the two tests. So does the one for clusters whose triangles the material's culling would all drop (`cluster_facing`), made
  in the mesh's space, where a mirrored or skewed draw needs nothing for it.

Shaders (procedure and per-language traps: [shader-change.md](shader-change.md)):

- The C++ build compiles no shader. The editor compiles the copy deployed into the runtime tree, and a failed
  compile keeps the old binary with no visible error: check with suite "eshader files" and the editor log.
- Languages differ where nothing warns: a matrix element read by index, both sides of `&&` and `?:` evaluated, a
  derivative of a fetch after a `discard`. Read "Language traps" there before writing shader math.
- No constant table indexed at run time: SPIR-V, GLSL and WGSL copy it per pixel (suite "shader constant tables").
- A debug view leaves production shader code byte-identical: debug paths live in the debug shader or behind a
  define, never in a reshaped shared helper.
- OpenGL rejects what every other backend accepts, only at run time and only by dropping the pass: an image
  named like any sampler uniform, an image at stage 8+, GLSL keywords as names, `rsqrt`. Two scripts find them
  offline: `scripts/scan_gl_image_names.py` (sources) and `scripts/validate_gl.py` (compiled GLSL), see
  [shader-change.md](shader-change.md#opengl-checks).

GI ([gi.md](gi.md) holds the contracts, frame order, quality rules and measuring):

- A GI view owns its reflections and AO: SSR steps aside for the GI reflections, GTAO / ASSAO for the GI
  short-range AO, and the indirect pass takes `GI_RESOLVE` over SSIL by its presence alone. Its volumetric fog takes
  the GI's light in place of the sky's while the Fog's Global Illumination is on ([gi.md](gi.md)). Where volumes turn the
  GI on only partly, `pipeline::hand_view_over_to_gi` fades the view's own effects out before the GI fades in.
- `camera::get_frustum()` is TAA-jittered: a cache keyed on it never holds with TAA on; key on the unjittered
  projection.

## How it works

Frame (`deferred::run_pipeline_impl`, `engine/engine/rendering/pipeline/deferred/pipeline.cpp`): each step is a
member taking the `run_context`; the steps live in `pipeline_geometry.cpp`, `pipeline_lighting.cpp`,
`pipeline_post.cpp`, `pipeline_shadows.cpp`, `pipeline_gi.cpp` and `pipeline.cpp` itself.

```text
begin_camera_frame            stats, instanced sources (camera runs only)
capture_reflection_probes     each due probe face is a nested run of the pipeline
prepare_passes                shadow maps, pre-exposure, GI scene, targets, TAA jitter
render_geometry               G-buffer of the decal receivers, decals, the other renderers; velocity buffer,
                              screen-space AO, the post-process mask
render_reflection_layers      probe layer (PBUFFER), Hi-Z, SSR (RBUFFER)
render_lighting               cloud shadow, irradiance SH, direct lights, GI or SSIL, indirect
render_sky_fog_and_particles  sky, fog, particles, GI world views
finish_camera_image           post (TAA, exposure, bloom, tonemapping, FXAA) with the post-process materials at
                              their Locations, overlays, upscale, PREV_DEPTH
                              (a probe capture blits its lit image to the output instead)
finish_run_batches            packs the skinning palette rows the run reserved
```

- Reflection probe bakes (`reflection_probe_system::bake_due_probes`): a face is a whole nested run, paid from one budget
  every camera of the frame spends, and views the GI reflections own bake only Environment probes. Bakes, the reflection
  layers and the occlusion contract: [reflections-and-occlusion.md](reflections-and-occlusion.md).
- `run_params` (`engine/engine/rendering/pipeline/pipeline.h`) carries the run: `run_type` (camera or probe
  capture), `pflags` (`deferred::pipeline_steps`; probe captures build theirs from 0), `limits`
  (`feature_limits`) and one `fill_<pass>_params` callback per optional pass, whose presence enables it.
  `pipeline::create_run_params` fills them from the post-process volumes (`resolve_post_process_volumes`) or the
  camera entity's components, then `apply_feature_limits` and `apply_feature_support` turn off what the project
  or the device does not allow; `apply_view_params` (`rendering_system.cpp`) applies the view's limits.
- The passes are members of `pipeline` (`engine/engine/rendering/pipeline/passes/`), loaded in `pipeline::init`
  and reported per `render_feature`. Each `gfx::render_pass` is one bgfx view; views run in id order.
- Render targets live in the camera's `gfx::render_view`: `tex_acquire(key, desc, on_create)` builds and
  rebuilds by description, `tex_acquire_transient(key, desc)` and `fbo_acquire_transient(key, attachments)` borrow
  for the run, `tex_find` / `fbo_find` return null when missing (transient entries first), `tex_get` / `fbo_get`
  assert, and `gfx::needs_recreate(fbo, {textures})` rebuilds a kept frame buffer when an attachment's identity
  changed.
- Calls into bgfx go to bgfx directly (`bgfx::setState`, `bgfx::setTexture`, `bgfx::setImage`, bgfx types too);
  `gfx::` free functions exist only where the engine adds behavior: `gfx::frame` / `gfx::frames` (eviction sees
  every frame), `gfx::dispatch`, `gfx::dispatch_indirect` and `gfx::submit_indirect` (skip what the device
  snapshot cannot run; bgfx checks only in debug builds). The `gfx::set_uniform` / `gfx::set_texture` overloads
  taking `gfx::program::uniform_ptr` are in `gpu_program.h`.
- Programs of features the settings may turn off build only while wanted (`gpu_program::set_wanted`; create
  them unwanted with `gpu_program(..., false)`); the object stays, so pointers to it stay valid.
  `gpu_program::begin()` rebuilds from reloaded shaders: gate a frame's work on it, not on `is_valid()`.
- Decals (`decal_pass`) draw between the two G-buffer phases (`g_buffer_phase`): renderers that do not receive
  decals draw after them, into the same G-buffer without a clear, and the velocity pass reads both phases' batches.
  The colour path blends into RT0 and RT2; the full path accumulates DBUFFER_A/B/C and resolves them over the
  decals' rectangle (the octahedral normal cannot blend in hardware). Decals read a depth copy, never the bound
  depth. Receiver Layers draw the receivers' layers through `mask_pass` (visible surfaces only).
- Post-process materials (`post_material_pass`) run per Location from the run's `post_process_materials`
  (`resolve_post_process_materials`: volume entries weighted by contribution, entries of one material blended,
  camera entries last), ping-ponging between two targets of the location's format; the last writes back through a
  colour-only frame buffer, since the location's own may hold the depth the materials read.
- Post-processing settings are ECS volume components (`engine/engine/rendering/ecs/components/`) merged by
  priority and blend weight in `volume_resolver.cpp`; a camera without volumes uses its own components. An effect
  that only some volumes hold fades by its strength: by its settings (`fade_bloom`, `fade_fog`, ...), or, for SSR, SSIL and
  GI, by `run_params::weights` where the pass's result joins the image. Auto exposure, tone mapping, FXAA and TAA
  switch.
- The editor's Scene and Game panels run the same pipeline into viewport frame buffers; ImGui, gizmos and the
  stats overlay draw outside it and are not in the scene's counts. Classify a visual bug first: pipeline
  output, editor overlay, or play-mode Game view.

Each indirect light term takes only the occlusion it has not resolved itself: `PBUFFER` (untraced), `RBUFFER` (traced) and
the G-buffer never hold screen AO, and direct light takes none. Read
[reflections-and-occlusion.md](reflections-and-occlusion.md) before adding a reflection layer, AO source or indirect term.

## Procedures

- Add a pass, a post-process volume or a debug view: [add-render-pass.md](add-render-pass.md).
- Edit or add a shader, deploy it into a running editor, refresh the committed binaries:
  [shader-change.md](shader-change.md).
- Device capabilities, `--gfx-disable`, WebGL 2 and WebGPU, shader buffers: [gpu-features.md](gpu-features.md).
- Render change tracking, the records models are culled and drawn from, shadow map caching: [change-tracking.md](change-tracking.md).
- Foliage changes: [foliage.md](foliage.md).
- Skipping what is hidden, of plants and clusters: [occlusion-culling.md](occlusion-culling.md).
- GI changes: [gi.md](gi.md). Tracing rays, for GI or anything else: [ray-tracing.md](ray-tracing.md).
- Skinned draws and palettes: [skinned-draws.md](skinned-draws.md). GPU memory paging: [gpu-paging.md](gpu-paging.md).
- Update bgfx, its patches or the shader binary version: [dependencies.md](../unravel-build-verify/dependencies.md).

## Verify

| Change | Suites (`unravel-tests --suite <name>`) |
|--------|------------------------------------------|
| Any shader | "eshader files"; compute shaders also "render feature shaders", "shader constant tables" |
| Feature requirements, device caps | "render feature support", "render feature shaders", "feature limits" |
| Render targets, `render_view` | "render view" |
| Culling, batching, instancing | "box index", "model culling", "model draw records", "render culling", "instanced draws", "skinning palettes" |
| Clusters | "cluster meshes" |
| Material properties, change keys | "render change", "shadow caching", "material instances" |
| Lights | "lights", "feature limits" |
| Shadows | "shadow atlas", "shadow caching", "cascade placement", "render culling" |
| Exposure, specular occlusion, fog | "pre-exposure", "specular occlusion", "fog" |
| Particles | "particle motion", "particle emitter desc" |
| Decals, see-through surfaces, post-process materials | "decals", "translucency", "post process materials" |
| Cameras and probes | "camera targets", "reflection probe bakes" |
| GI | see [gi.md](gi.md) |

- Build `engine`, `editor` and `tests` in the configured tree (`unravel-build-verify`), deploy `engine_data`.
- Check the Scene and the Game view, edit and play mode, and a reflection probe capture when the pass runs in
  probe runs.
- New or renamed images, samplers or uniforms, or a shader change that reaches OpenGL: run both OpenGL check
  scripts ([shader-change.md](shader-change.md#opengl-checks)).
- New or renamed shader resources, or a pass that rasterizes into an atlas: run the editor with `-r opengl` and
  compare the debug views with `-r dx11` (G-buffer views first, then lighting). `-r` takes dx11, dx12, vulkan,
  opengl or metal; an unknown name (d3d11) falls back to bgfx's default renderer without a warning.
- A feature with a fallback: run with `--gfx-disable=<names>` ([gpu-features.md](gpu-features.md)).
- A swap chain, fence or frame-pacing change: run the editor on that backend with panels floated into their own
  windows (several swap chains), enter and leave play mode, resize. A report names what was not run.
- Draw counts and batching: the viewport stats overlay (`pipeline_stats`).

## Entry points

| Purpose | Path |
|---------|------|
| Frame steps, run context | `engine/engine/rendering/pipeline/deferred/pipeline.h`, `engine/engine/rendering/pipeline/deferred/pipeline_internal.h` |
| Run params, passes, volumes | `engine/engine/rendering/pipeline/pipeline.h`, `engine/engine/rendering/pipeline/volume_resolver.h` |
| Passes | `engine/engine/rendering/pipeline/passes/` |
| Programs, uniform order | `engine/engine/rendering/gpu_program.h` |
| Lines, trails: builders, draw helpers, pipeline step | `engine/engine/rendering/dynamic_geometry/`, `engine/engine/rendering/pipeline/deferred/pipeline_dynamic_geometry.cpp` |
| bgfx layer: targets, views, caps | `engine/core/graphics/render_view.h`, `engine/core/graphics/render_pass.h`, `engine/core/graphics/device_caps.h`, `engine/core/graphics/graphics.h` |
| Feature requirements | `engine/engine/rendering/render_feature_support.h` |
| Shadows | `engine/engine/rendering/shadow.h`, `engine/engine/rendering/light.h` |
| Renderer, launch options | `engine/engine/rendering/renderer.cpp` |
| Shared shader code, ray tracing API ([ray-tracing.md](ray-tracing.md)) | `engine_data/data/shaders/tracing/rt_world.sh`, `engine_data/data/shaders/tracing/rt_screen.sh`, `engine_data/data/shaders/lighting.sh`, `engine_data/data/shaders/fs_pbr_lighting.sh`, `engine_data/data/shaders/shaderlib.sh` |
| Debug views, stats overlay | `editor/editor/hub/panels/visualization_modes.h`, `editor/editor/hub/panels/viewport_stats_overlay.cpp` |
