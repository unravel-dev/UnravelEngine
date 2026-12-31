# GPU features and devices

How a rendering feature decides whether the device runs it, how to test fallbacks on a desktop, what WebGL 2 and
WebGPU change, and the shader buffers that keep vertex shaders within the weakest devices.

## Device snapshot

- `gfx::get_device_caps()` (`engine/core/graphics/device_caps.h`) is taken once after bgfx starts, masked by
  `--gfx-disable`; features decide from it, never from `bgfx::getCaps()`. The header documents each field and
  `can_*` question. What bgfx does not report (`has_depth_blit`, `renders_in_tiles`) is worked out in
  `make_device_caps`: a new such question goes there, not into a feature.
- Minimum requirements are checked on the real device at init (`get_missing_minimum_requirements`); a device
  without them gets a message box. On OpenGL ES (WebGL 2) compute is a feature, not a minimum
  (`gfx::is_compute_required`).
- Many phones on Vulkan have no `has_draw_indirect` (it takes multi-draw indirect and a first instance in the
  arguments): an indirect path keeps a CPU fallback. OpenGL ES, and a WebGPU device without the feature, draw indirectly
  from the first instance alone: `has_indirect_first_instance` tells.
- Indirect draws go through `gfx::submit_indirect`, never `bgfx::submit`: Intel's Vulkan driver on Linux loses draws of a
  call that takes several, and can hang the GPU, when compute wrote the arguments in the same frame. There it submits them
  one by one (`has_reliable_multi_draw`).
- Video decoding: [video-clips.md](../unravel-assets/video-clips.md) (skill `unravel-assets`).

## Feature requirements

- `render_feature` (`engine/engine/rendering/render_feature_support.h`): each feature's row
  (`render_feature_requirements`) lists what it needs of the device, the features it depends on and the compute
  shaders it owns. `get_render_feature_support()` holds the resolution with a reason sentence for each unavailable
  feature, and `runs_shader` drops the compute shaders of features the device does not run.
- An image declared `IMAGE*_RO` is a texture binding on D3D and needs no row entry; a read through a read-write
  binding is a typed UAV load on D3D (`image_access::read`).
- WebGPU and Metal read and write a fixed list of formats through one binding, never RG11B10F
  (`gfx::allows_read_write_format`). The row names the format bound there instead
  (`image_need::read_write_fallback`), and the shader declares the same one under both languages, as
  `GI_BOUNCE_ATLAS_FORMAT` does.
- Where it applies: `apply_view_params` (`rendering_system.cpp`) takes the device limits in every view, the
  project's `feature_limits` where the view uses the project's settings, and then the camera's own Allowed Features;
  `pipeline::apply_feature_support` turns GTAO (ASSAO takes over), ASSAO and auto exposure off; the other features
  check `is_available` where they decide to run.
- A new compute pass lists its storage images and binding count in its row: suite "render feature shaders" reads
  the committed compiled shaders and fails a binding, format, dimension or access the row does not list. Every
  stage, buffers and samplers included, stays below 8 for a pass that must run at D3D11 feature level 11_0.
- The editor shows unavailable features under the Allowed Features rows, on components tagged with
  `COMPONENT_RENDER_FEATURE_ATTRIBUTE` and in the profiler's GPU Resources; MCP `editor_get_status` has a
  `graphics` block. What the project's or the previewed profile's `feature_limits` turn off shows on the components of
  `for_each_limited_component` (`editor/editor/audit/limited_components.h`).

## Testing fallbacks on a desktop

- `--gfx-disable=<names>` masks the snapshot. The names are listed at `gfx::parse_device_caps_mask`
  (`device_caps.h`): capabilities (`compute`, `depth_blit`), `bindings<count>`, one format's use
  (`format:rg11b10f:write`) and one rendering feature alone (`feature:foliage_occlusion`). Compute programs fail to
  build under `compute`, as on a real device.
- Device profiles: D3D11 feature level 11_0 is `bindings8,image_rw,typed_image_loads`; a phone without
  multi-draw is `draw_indirect`, one that takes a single indirect draw a call `multi_draw`; WebGL-like vertex shaders are `vertex_storage_buffers` (also with `-r opengl`).
- Run the Scene and Game views and the debug views with the mask, and check the unavailable features show their
  reason.

## WebGL 2 and WebGPU

- The web player ships both bgfx renderers; `--graphics webgpu|webgl2` picks one. The page chooses it
  (`game/web/wwwroot/graphics.js`, tested by `node --test game/web/tests/graphics.test.mjs`) from the manifest's
  `graphics` block and passes `--graphics-fallback <reason>` (`renderer::get_graphics_fallback_reason`, C#
  `Graphics.fallbackReason`); `?graphics=webgl2` or `?graphics=webgpu` in the page address forces one where the
  build ships it. `RenderFeature` and `GraphicsFallbackReason` in `Graphics.cs` mirror the engine's enums by value
  (static_asserts in `graphics_bindings.cpp`).
- WebGL 2 shaders are GLSL ES 3.00; bgfx's GL renderer treats a failed compile as fatal, so variants needing
  ES 3.1 and all compute shaders are cooked without code.
- ANGLE links every program at creation, at a cost growing faster than the shader: the deferred lighting loads
  only the light programs the effective limits allow (`deferred::update_light_programs`), and `limit_light` clamps
  lights to them.
- ANGLE on Direct3D 11 crashes the browser's GPU process at link ("GPU process exited unexpectedly", context lost)
  on an early return before a loop of texture reads: SPIR-V Cross writes it as a `do { ... break; } while(false)`
  block. Branch around the reads instead (an `if` with no return, derivatives taken before it, explicit-gradient
  reads inside), as `mg_terrain_surface_at` does. Reproduce it outside the game by linking the cooked `.essl`
  variant in a WebGL 2 page.
- ANGLE on Direct3D 11 counts `gl_VertexID` from an indexed draw's lowest index when it streams the vertices
  (buffers the CPU updates): a shader that needs a vertex's index reads it from an attribute.
- Depth copies go through `depth_copy_pass`: a blit where `device_caps::has_depth_blit`, else a draw that writes
  depth.
- OpenGL ES samples depth textures (without comparison) and 32-bit float textures (without
  `OES_texture_float_linear`) only point-filtered, else they read zero; bgfx forces point sampling for them.
- WebAssembly is 32-bit: code that aligns or masks a 64-bit value through `size_t` drops its top half. bgfx's shared
  dynamic buffers carry their buffer handle there, so such a cast puts every CPU-updated dynamic buffer in handle
  0's buffer (WebGL 2: `bufferSubData: buffer overflow`). `?arg=--gfx-check-vertex-streams` in the page address
  shows it.
- WebGPU grants the core storage-texture and workgroup limits ([shader-change.md](shader-change.md)). Texture
  readback completes from the browser's event loop: the web player has no Asyncify, so bgfx maps it with spontaneous
  callbacks instead of waiting.
- To debug a WebGL frame, read each frame buffer's color attachments back from the page (a browser init script
  wrapping `framebufferTexture2D` and the draw calls) rather than guessing from the final image.
- A hidden browser pane renders no frames, so the engine never runs there: check a web build in headless Edge with a
  profile folder of its own (`--headless=new --user-data-dir=<scratch> --enable-logging=stderr`, the page's
  console lines arrive as `CONSOLE` lines); ANGLE's first frame there can take about a minute.

## Shader buffers

- `shader_buffer` (`engine/engine/rendering/shader_buffer.h`) is data a vertex shader reads by index: a storage
  buffer, or without `render_feature::vertex_storage_buffers` (WebGL 2, GLES without vertex storage buffers) a
  texture. Bone palettes ([skinned-draws.md](skinned-draws.md)), baked animation rows and particle data use it.
- A shader declares and reads it with the macros of `shader_buffer.sh` and has a texture twin of each such variant,
  which defines `SHADER_BUFFER_TEXTURES` and is named `<variant>_textures` (`textures` for `default`). `gpu_program`
  picks the twin itself, so programs name the plain variant (particles pick theirs with
  `get_shader_buffer_variant`; their storage is their own). Suite "eshader files" requires a twin for every vertex
  variant WebGL 2 cannot compile.
- Texture storage needs `shader_buffer::init()` before its programs are created (GL wires samplers at link time).
  A draw binds storage holding every row reserved so far; growth retires the old storage once the frame is done.
- Particles without `render_feature::particle_storage_buffers` (no compute, or no vertex storage buffers) read
  textures through `vs_particle.eshader`'s `*_textures` variants (`ps_soa::get_particle_data_storage`), and the
  CPU writes the records, culls and sorts.
