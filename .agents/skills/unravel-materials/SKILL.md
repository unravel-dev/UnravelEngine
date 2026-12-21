---
name: unravel-materials
description: >-
  UnravelEngine materials: material graphs (every material is a node graph; the Standard graph is the default),
  .mat assets, the G-buffer shaders generated from graphs, model material slots and per-renderer material
  instances. Use when changing a .mat, a graph node, the graph compiler or the Material Graph window, material
  instances and their batching, or choosing between an asset edit and an instance override.
---

# Unravel materials

Materials as node graphs: the graph model, node library and compiler (`engine/engine/rendering/material_graph/`),
the shared shader side (`engine_data/data/shaders/material_graph/`), the Material Graph window
(`editor/editor/hub/panels/material_graph_panel/`), the shipped example graphs
(`editor_data/data/material_graphs/`), and the material assets, slots and instances that use them
(`engine/engine/rendering/material.h`, `engine/engine/rendering/material_instance.h`). The deferred pipeline that
draws them: skill `unravel-rendering`. Driving materials through the editor's MCP tools: the editor's guide
`editor_data/data/mcp/skills/material-graphs.md` (MCP `skills_get`, name `material-graphs`).

## Gotchas

- Every material is a `graph_material`; there is no other material type. A `.mat` holding a `pbr_material`
  loads as `legacy_pbr_material` and becomes the Standard graph right after the load (`upgrade_legacy_material`,
  in `load_from_file`); the material format version (`get_format_version<material>`) recompiles such files. The
  engine defaults `standard.mat` / `fallback.mat` keep the ids of the keys `engine:/embedded/standard` /
  `engine:/embedded/fallback`, which still resolve (`asset_manager::resolve_default_material_key`). The name is
  "Metallic" everywhere (parameter, map, C#, MCP keys, shaders); only `pbr_material` files and the instances
  saved over them read "metalness".
- A vector never links into a float, directly or through a dynamic node the link widens: the editor refuses the
  link with the reason and the compiler reports an error. Components are read explicitly (R/G/B/A outputs, split
  pins, `"node.pin.r"` links, Swizzle). Conversions that keep data stay implicit (float broadcast, wider vector
  into a narrower one).
- A compile's by-products stay in the compiled cache: a graph material's shader is one file per renderer beside
  the compiled material (`compiled/<name>.mat.asset.dxil`, ...), removed and renamed with it, cooked per renderer
  by deploys. The data folder holds only the `.mat` (what a person or agent writes); generated files in data are
  for imports a user edits afterwards, such as a model's default materials.
- A per-renderer look goes through a material instance, never a side channel next to the material system (a
  per-renderer tint or scale carried outside the material). A batching cost of instances is fixed in the
  instance or renderer path, not by a second API. Scripts get the same object: a `MaterialInstance` made from a
  material, never parallel value types.
- A material instance never writes the `.mat`; it lives in the scene or prefab. A reusable look is a `.mat` asset;
  which asset a model uses is its slot.
- Generated code never names a texture: samplers are named by index (`MATERIAL_GRAPH_MAX_TEXTURES` of them,
  registered before any graph program for the OpenGL uniform order) on stages clear of the skinning palette's.
  Picking a texture recompiles nothing; a Normal Map reads its texture's channel layout at draw time
  (`u_mg_normal_channels` from `gfx::texture::get_normal_map_channels`).
- The generated shader writes the Surface Output's defines (`MATERIAL_TWO_SIDED`, `MATERIAL_OPACITY_MASK`,
  `MATERIAL_SPECULAR_WORKFLOW`, ...) before its includes: `material_graph.sh` and the mains test them with `#if`.
- A value-only edit keeps the code hash and runs no shaderc (`has_same_material_graph_code` ignores values and
  editor layout). Materials with the same code share one shader file content, one loaded `gfx::shader`
  (`graph_shader_cache` in `asset_reader.cpp`) and one set of programs: bgfx holds a fixed number of programs.
- The compiler never fails: problems are reported per node and faulty values replaced by defaults. Until a
  shader exists, or when it fails to compile, the material draws the default surface (`fs_deferred_geom.eshader`
  with the Standard defaults).
- At most `MATERIAL_GRAPH_MAX_TEXTURES` (15) textures and `MATERIAL_GRAPH_MAX_PARAMETER_REGISTERS` (64) parameter
  registers per graph.
- Overrides of parameters in registers 0..3 keep the shared instanced draw (`material_instance::shares_draw`);
  textures, later registers and graphs whose vertex stage computes values (World Position Offset, Vertex
  Interpolators: `computes_vertex_values`) draw on their own. Overrides that feed nothing
  `render_interest::shadow_caster` reads cast with the shared material (`model::get_shadow_material`), so they keep
  one shadow batch.
- World Position Offset hooks into the shared G-buffer and velocity mains (`deferred_geom/vs_deferred_geom.sh`,
  `velocity/vs_velocity.sh`, one `MATERIAL_WORLD_POSITION_OFFSET` hook each); their position math stays identical
  for the velocity pass's EQUAL depth test: change both or neither.
- An Opacity Mask (or a Discard node) clips the shadow too; a mask that reads time, the camera or the screen keeps
  its caster out of cached shadow maps (`is_shadow_animated`).
- Blend Mode (the Surface Output setting): Opaque and Dithered draw in the G-buffer; Translucent, Premultiplied,
  Additive and Modulate draw in the translucency pass after the lighting (`material_graph/fs_material_graph_forward.sh`
  with `mg_forward.sh`), sorted with the particles by Sort Priority then distance (`is_drawn_before`). Every
  "make it see-through" default (old files' translucent "on", glTF BLEND, legacy PBR Blend, transmission) maps to
  `k_default_translucent_blend_mode` (Dithered today): change that one constant to change them all. See-through
  surfaces occlude nothing for the GI; a forward surface casts a shadow only with Cast Shadow Dithered.
- The Blend Mode row and the Material Graph window set the mode through `apply_material_graph_blend_mode`: a
  see-through mode links an unlinked Opacity to the alpha of what feeds Base Color (the Standard graph's
  `albedo.out.a`), so the colour's alpha, an instance's included, is the Opacity; Opaque removes that link again
  unless an Opacity Mask Clip masks by it. A linked Opacity makes an Opaque surface masked, and a masked surface draws
  its own shadow program (`draws_own_shadow`) in every shadow pass.
- A Dithered surface's Opacity and an Opaque surface's Fade draw exactly that share of the pixels
  (`mg_is_dithered_out` in `mg_gbuffer.sh`: alpha <= dither, the dither spread evenly over 0 to 1), as the shadow
  caster's dither does: 0.1 draws a tenth, matching Translucent's coverage in linear light. A masked surface's Opacity
  Mask Clip is a threshold with a dither band instead.
- The Surface Output's Fade (`MATERIAL_FADE_PIN`) dithers an Opaque surface out where the camera sees it
  (`MATERIAL_FADE`, G-buffer only); its shadow, the GI's cards and impostor bakes keep it whole, so it is a coverage of
  no cached aspect (`render_change::none`). The Standard graph links its Base Color parameter's own alpha there
  (`base_color.a`, not the colour map's: an opaque texture's alpha often holds something else) unless it masks by its
  alpha; Standard graphs saved before format version 2 get the link on load (`upgrade_standard_material_graph`).
- A forward graph's own textures get the stages the engine leaves: 7 lit, 13 unlit, one fewer per scene read
  (`get_material_graph_max_textures`, `get_forward_scene_texture_stages`); mg_forward.sh's stage defines and those two
  functions change together, with the "material graphs" suite's stage checks.
- Particles draw materials and nothing else: every sprite, trail and ribbon batch is a Surface material with
  Particle Use (`MATERIAL_PARTICLE_USE_SETTING`, which applies with a Blend Mode of the translucency pass), drawn by
  `particles/vs_particle.eshader`'s `graph` variants with the material's `particle` / `particle_unlit` /
  `particle_velocity` fragment variants (`fs_material_graph_particle.sh`, `mg_particle.sh`,
  `particles/particle_shading.sh`). An emitter without a material, or with one that cannot draw particles
  (`particle_emitter_component::has_unusable_material`), draws `DEFAULT_PARTICLE_MATERIAL_KEY`.
- A lit particle material is matte unless its graph sets Roughness or Metallic (Specular or Glossiness in that
  workflow) on the output or on the Make Material Attributes it reads (`is_output_reflectance_given`): then the
  compiler defines `MATERIAL_PARTICLE_SPECULAR` and the particle main adds what the surface reflects
  (`particle_reflected_light`: the sun's highlight by the mesh surfaces' `StandardShadingDirect` for emitters whose
  Lighting is Surface, and the per-particle ambient light as the environment, in the pixel's own orthonormal
  frame). It fades with the Opacity in every blend mode: a Premultiplied graph's colour carries its Opacity, the
  reflected light does not. The shipped particle materials set neither pin.
- A particle draw leaves a graph 4 textures (lit) or 7 (unlit), one fewer with a Scene Color read, at the stages
  `get_material_graph_particle_texture_stage` gives; the generated shader declares each sampler at both stages under
  `#if MATERIAL_PARTICLE`. The stages, `mg_particle.sh`'s `PARTICLE_SCENE_COLOR_STAGE`, `particle_gpu_schema.h` and
  the suite's stage checks change together.
- The particle varyings are one contract between `vs_particle.eshader`'s `[outputs]` and the compiler's
  `PARTICLE_SHADER_INPUTS`, by name and type. No varying of a material's mesh variants may have another type in
  `vs_particle.eshader` either: `gpu_program::find_refusal` compares the two files, not the two variants, and refuses
  the program.
- A lit material is lit as the emitter's Lighting says: Unlit draws `particle_unlit` (its Base Color is light the
  particle gives off), Volumetric and Surface draw `particle` with the `graph_lit` vertex variant. A material whose
  Shading Model is Unlit has no `particle_unlit` variant and is never lit. The Normal channel is in the quad's frame;
  left unlinked (`MATERIAL_NORMAL_LINKED` absent) a lit particle shades as a sphere.
- The engine's Standard particle materials (`engine_data/data/materials/particles/`) are the output of
  `make_particle_material_graph` (`particle_material.h`), one per Blend Mode, mask texture and normal map. After
  changing the generator, write them with `UNRAVEL_WRITE_PARTICLE_MATERIALS=1 unravel-tests --suite "material graphs"`;
  the suite fails while a file differs. Their texture nodes are named Texture and Normal Map
  (`PARTICLE_TEXTURE_NAME`, `PARTICLE_NORMAL_MAP_NAME`), which an emitter overrides in its material instance, and
  filter trilinear: anisotropic filtering costs a read and gains nothing on a quad that faces the camera.
- The material a new Line or Trail draws with (`engine_data/data/materials/strip.mat`) is generated the same way
  (`make_strip_material_graph`, `dynamic_geometry_material.h`) and written by the same run. It is Dithered, so a
  colour's alpha fades it smoothly, and a Dithered surface casts no shadow: a rope that should cast takes an Opaque
  material.
- An emitter's look setters (`set_blend_mode`, `set_texture_mode`, `set_texture`, `set_normal_texture`) pick among
  the Standard particle materials and set instance overrides; a material of the project's own keeps its Blend Mode.
  Scenes saved with those keys load through the same setters (`load_legacy_look`), and prefab overrides of the old
  keys are restated on `render_material` and `material_overrides` (those properties' `replaces` attribute,
  `restate_replaced_overrides` in `prefab_component.cpp`).
- Emitters batch by what their materials bind (`graph_material::get_draw_hash`, cached per emitter by
  `particle_emitter_component::refresh_material`, and `graph_material::binds_same_draw` in `is_same_particle_batch`,
  `pipeline.cpp`), not by material object: two instances with the same overrides share a draw, and so do two
  materials of the same code. The loader's shader handles carry their material's key and no uid: a shader is told
  apart by its code's hash (`get_shader_hash`) and its loaded object (`asset_handle::version`), never by `uid()`. A
  ribbon's batch clamps the textures that read as their texture says (`material_draw::address_mask`).
- A particle's Refraction bends by the Normal channel alone, in every variant: without a Normal linked nothing
  bends, whatever the emitter's Lighting.
- GI on forward surfaces: a lit graph whose textures and scene reads fit MATERIAL_GRAPH_MAX_FORWARD_GI_TEXTURES (5)
  also compiles "gi" / "oit_gi" (FORWARD_GI), which read the radiance cache's indirection and per-probe L1 SH on
  stages 6 and 5. The deferred pipeline draws them only when its GI updated the cache this frame
  (`pipeline::get_forward_gi_cache`), and the see-through models mark the cache cells around them
  (`deferred::collect_translucent_gi_points`). The SH pass (`cs_gi_rc_sh`) starts the first frame such surfaces mark
  points (a full pass) and then runs over the traced probes every frame until the cache is released; a scene without
  them never runs it. Lit particles of an emitter whose Ambient Light is Global Illumination read the same SH per
  particle and mark the cache the same way (skill `unravel-rendering`).
- GI Reflections (`gi_reflections`, opt in): a graph with the "gi" variant also compiles "gi_layer"
  (FORWARD_GI_LAYER: octahedral normal, metallic, roughness in G-buffer target 1's layout, discarding behind the
  opaque depth read at stage 6) and "gi_reflect" / "oit_gi_reflect" (FORWARD_GI_REFLECTIONS: the traced result on
  the probe's stage 14 in place of the probe). `deferred::run_gi_reflection_layer` draws the layer after the opaque
  GI reflections and `gi_reflection_pass::run_front_layer` traces it with the reflection shaders' "front" variants
  over the layer's screen box plus a 32-pixel margin; a fragment uses the result only inside the region written this
  frame (u_fwd_gi_region) where its camera distance matches the layer's (alpha) within 1%. Models whose screen box
  is under 64 x 64 pixels skip the layer: a trace costs the latency of its longest rays however few pixels it has.
  While the GI owns the view's reflections an opted-in surface always draws "gi_reflect" (never the sky-only probe):
  untraced fragments, a switched-off project and small models take the radiance cache's lobe. No such model in
  view: no draw, no trace, the targets released. The project switch is
  `gi_project_settings::translucent_reflections`.
- The binding (`material_graph_binding`, meta/rendering/graph_material.cpp) is binary in compiled materials: a new
  field goes at the end of SAVE and LOAD alike, with a material format bump (`asset_extensions.h`). A LOAD of a key
  SAVE does not write desyncs every later field and can allocate without bound.
- The GI treats a material as a light source from `graph_material::get_emissive_estimate`: the constants and
  parameters along Multiply nodes into Emissive, a texture reading white; anything else there is unknown and no
  light source.
- A material depends on the `.sh` and `.mgraph` files it reads: editing `material_graph.sh` or a material function
  recompiles every material using it.
- Textures and Material Attributes are values that are no numbers (`is_material_value_numeric`): they pass through
  reroutes, Static Switches, function inputs and calls and into Custom, never into math. A texture value is a
  sampler name written where it is read (GLSL has no sampler variables); a texture node reads the provider its
  Texture input reaches (`find_texture_provider`), which holds the sampler. Address and Filter are bound, not
  compiled: `has_same_material_graph_code` drops them.
- A graph whose pixels read the object's transform (`MATERIAL_OBJECT_DATA`), Vertex Interpolators
  (`MATERIAL_INTERPOLATORS`), the vertex colour (`MATERIAL_VERTEX_COLOR`, Vertex Color) or the second UV set
  (`MATERIAL_UV1`, Texture Coordinate's UV Index) has a vertex shader of its own without any offset; its draws need
  it (`graph_material::reads_vertex_outputs`: no fallback to `vs_deferred_geom`, whose varyings differ). The
  generated vertex shader declares `a_color0` / `a_texcoord1` only where a stage reads them
  (`MATERIAL_*_ATTRIBUTE`), and each one read takes an interpolator from the varying budget.
- `MaterialInputs::color0` and `uv1` are white and a copy of `uv0` wherever no varying carries them (decals,
  post-process, previews, graphs that do not read them); every main sets them (`mg_set_vertex_attribute_inputs`).
- Shader helpers in `material_graph.sh` compile for FXC too: a loop variable stays in the enclosing scope (two
  loops in one function need their own names), and a struct not yet whole cannot be an `inout` argument (the mains
  fill `MaterialInputs` with macros). Derivative helpers stay inside `#if BGFX_SHADER_TYPE_FRAGMENT`.
- FXC cannot return early from a pixel shader function before code that takes derivatives (texture samples,
  `dFdx`): it flattens every such return, at any optimization level, and hundreds of them take it minutes. Generated
  code keeps early returns out of FXC's path: the swatch preview selects its colour there (`PREVIEW_SELECTION` in
  `material_graph_compiler.cpp`, `BGFX_SHADER_LANGUAGE_HLSL && !BGFX_SHADER_LANGUAGE_DXIL`) and returns elsewhere.
- WebGL 2 on ANGLE (Direct3D 11) crashes the browser's GPU process at link ("GPU process exited unexpectedly",
  context lost) on an early return before a loop of texture reads: SPIR-V Cross writes it as a
  `do { ... break; } while(false)` block. Node code branches around its reads (an if with no return, derivatives taken
  before it, explicit-gradient reads inside) instead of returning early (`mg_terrain_surface_at`). Reproduce outside the
  game by linking the cooked `.essl` variant in a WebGL 2 page.
- Tint (WGSL) asserts on a constant that folds to infinity or NaN: a node's defaults never divide by zero or take
  the log of 0.
- A compiled material keeps its binding (`material_graph_binding`: parameters and registers, textures, the traits
  of its code) beside the hash of its code, so loading it compiles nothing; `set_graph` compiles (editing), a
  binary load takes the saved binding (`take_compiled`) and a copy takes its source's. A binding and the shader it
  binds come from one compile: never pair a material with shader files of another code hash.
- Quality Switch is resolved when the graph compiles (`material_graph_compile_options::quality`). The editor
  compiles High; a profile's Material Quality (`settings::graphics_settings::material_quality`, Low on new Android
  and Web profiles) makes a deploy cook Low for every renderer, the editor's included
  (`is_compiled_beside_material` counts High only), and cook the material too (`cook_graph_material`: the Low
  hash and binding), which ships in place of the editor's compiled one.
- Editor-private scenes (the graph window's 3D preview, inspector previews) are unloaded and reloaded into new
  entities on a script recompile and at play end: code keeping entity handles into one checks them at every use
  and rebuilds (`material_graph_scene_preview`).
- The output node is the domain (`material_domain`: `surface_output`, `decal_output`, `post_process_output`;
  `get_material_graph_domain`, `set_material_graph_domain` keeps links by pin name). A node's `domains` mask says
  where it works; one of another domain is an error and reads its default. Each domain's generated shader includes
  its own main (`fs_material_graph_gbuffer.sh`, `fs_material_graph_decal.sh`, `fs_material_graph_post.sh`) and
  takes as many textures as that main leaves stages for (`get_material_graph_max_textures`: 15, 12, 7). A
  `graph_material_programs` serves one domain (`init(vs, domain)`): a decal or post material on a model slot gets
  no program and draws the default surface.
- A decal's texture reads take their mips from the surface (neighbour depths), not the screen quads: a read at a
  UV computed from the decal's inputs re-evaluates that UV at the neighbours (`mg_decal_uv_<node>`), others fall
  back to the screen's gradients. Scene Texture reads the decal's receiver, never the scene colour (lighting has
  not run).
- Run Where Mask and Scene Texture Custom Mask / Custom Depth set the `material_scene_texture_custom_*` bits; the
  pipeline draws the post-process mask only while a run's materials have them (`run_post_process_mask_pass`).
- Terrain nodes (`mg_terrain.sh`): Terrain Layers, Terrain Layer Weight and Terrain Coordinates are drawn only by a
  terrain (MATERIAL_TERRAIN_LAYERS, stages 13-15, 12 graph textures; the compiler's `TERRAIN_LAYERS_CODES` decide it);
  a layer's tiling (rotation, break up, far size) is two vec4 per layer in `u_terrain_layer_params`
  (`make_terrain_layer_params`), read in `mg_terrain_layer_read`; Terrain Surface and Height Above Terrain are a mesh's (MATERIAL_TERRAIN_BLEND, the heights at
  stage 12 as well, 11 graph textures), bound by `deferred::submit_graph_material` through
  `terrain_renderer::bind_blend` (stand-ins without a terrain: every declared texture is bound). Neither define reaches
  a translucent, particle or preview shader, nor the vertex stage (the code reads derivatives). Their uniforms are
  made at pipeline init, before any graph program (OpenGL links only uniforms that exist), and a graph with either
  casts the default shadow: the shadow passes bind no terrain. Texture-array reads with explicit derivatives live in
  `mg_terrain.sh` (`mg_terrain_texture_grad`): `bgfx_shader.sh` is overwritten from bgfx on every build.
- A pin with a Low quality default (`material_pin_def::has_low_quality_default`, Side Projection) reads it at Low
  Material Quality while the graph leaves it at its default value (compared over the pin's width): a graph keeps the
  cost on phones and the web only by linking a constant.

## How it works

The Standard material is a graph (`make_standard_material_graph` over a `standard_surface`,
`standard_material.h`): its values are parameters named as the old PBR inspector named them ("Base Color",
"Roughness", ...), its maps named texture nodes ("Color Map", "Normal Map", "Roughness Map", "Metallic Map",
"Emissive Map", "AO Map"; "Specular Map" in the specular workflow), and one map packing roughness and metallic is
the named Static Switch "Packed Metal Roughness". New materials, imports, MCP and C# all build it
(`make_standard_material`). `find_standard_property` maps the PBR property keys (`base_color`, `color_map`) to
those names and `make_standard_parameter_value` converts values (picker colors are sRGB, parameters linear);
`resolve_standard_property` answers a script's `MaterialProperty` on either workflow (Roughness on a specular
material is 1 - Glossiness), and a property the graph lacks warns once per material. Instances saved over a PBR
material load their overrides as Standard parameter and texture overrides, and a whole PBR material kept per slot
by older saves becomes its differences (`material_instance::set_legacy_copy`). PBR Blend becomes the Surface
Output's default see-through Blend Mode; an opaque base color below alpha 1 dithers at Opacity Mask Clip 0.25. The cull type
is read only (Two Sided and Cull Front Faces settings); `for_each_material_property` skips read-only data.

Specular workflow: the Surface Output's Workflow setting (`MATERIAL_WORKFLOW_SETTING`). Specular shows Diffuse
(the base_color pin), Specular and Glossiness and hides Metallic / Roughness; the generated shader defines
`MATERIAL_SPECULAR_WORKFLOW` and `fs_material_graph_gbuffer.sh` converts per pixel with `mg_specular_to_metallic`
(`material_graph.sh`, in sRGB-encoded space; C++ twin `convert_specular_to_metallic`). One G-buffer serves both.
The importer keeps KHR_materials_pbrSpecularGlossiness in this workflow with its own maps; a Phong material
imports metallic (metallic 0, roughness from shininess), its specular color a highlight tint.

Compile and draw:

- A `.mat` (`graph_material`, polymorphic name `"graph_material"`) holds the graph. Its compile
  (`compile_graph_material_shader` in `editor/core/asset_compiler/asset_compiler.cpp`) generates the G-buffer
  fragment shader (the shared main is `fs_material_graph_gbuffer.sh`), records the hash of the generated code and
  compiles it beside the compiled material for the renderer the editor draws with; deploys cook every renderer
  they ship (`editor/core/deploy/shader_cook.h`). The loader gives the material its renderer's shader
  (`attach_graph_material_shader`, `asset_reader.cpp`).
- `graph_material_programs` makes one program per shader object and variant pair at its first draw and releases
  unused ones; `submit_geometry_material` (`pipeline_geometry.cpp`) draws with it.
- A masked graph gets four shadow caster variants (`fs_material_graph_shadow.sh`); its overrides share the
  G-buffer draw because its shadow casters are keyed by the resolved material.
- The Surface Output's Opacity Mask Clip and Camera Fade Distance are inputs (a parameter linked there is per
  instance); the generated shader writes them into `MaterialSurface`, which the G-buffer and shadow mains read.
  Older files' `opacity_mask_clip` setting is upgraded on load (`upgrade_material_graph`).

Per-instance values and batching:

- A parameter's Per Instance setting (default on) puts it among the first registers, vectors first, then scalars
  four to a register; the others follow. The Standard graph lays out Base Color, Subsurface Color, Emissive Color,
  then Emissive Intensity / Roughness / Metallic / Bumpiness there (Tiling, Alpha Cutoff, Dither Threshold and the
  specular color are the material's).
- The generated shader reads registers 0..3 through `MG_PARAM0..3`: its `instance_material` variant takes them
  from `MaterialInputs::instance_register0..3` (`graph_material::write_instance_constants`,
  `instance_material_vertex_data`).
- `graph_material::set_parameter` / `set_texture` set values by name over the graph's (scripts' shared edits,
  restored after play); `material_instance::set_graph_parameter` / `set_graph_texture` override them per
  renderer, saved as `"graph_parameters"` / `"graph_textures"` objects in the instance. A values-only `set_graph`
  marks only what the changed defaults feed, and instances sync changed overrides by name.
- A load whose path filter lists some of an instance's overrides, as editing several entities at once does, merges
  them into the instance it loads over (`is_instance_listed_in_part`): a listed override the document has is set,
  one it lacks is reverted, the others stay. A slot past the model's saved list (one without overrides) reverts the
  listed ones (`revert_listed_overrides`).
- Each parameter and texture carries the `render_change` aspects its Surface Output channels feed
  (`material_graph_parameter::changes`), so an emissive edit leaves cached shadows alone. GI recaptures caused by
  per-instance values are rate-limited (`gi_surface_cache::gate_instance_values`).
- `copy_material_values` copies a graph material's graph, values and shader through
  `material::copy_unreflected_values`, so a resolved instance and the play restore follow the shared material.
- C#: `SetFloat(string, ...)` and the other named accessors on `Material` and `MaterialInstance`; a
  `MaterialProperty` key goes through `resolve_standard_property`.

Editing surfaces:

- The inspector lists Parameters, Textures and Switches in graph order: a row is named by the node's Parameter
  Name (an id without one reads in words, "color_map" -> "Color Map") and hinted by its Description. It edits the
  graph's defaults and textures (`set_material_graph_parameter_default`, `set_material_graph_node_texture`), one
  undo step per finished edit, with no recompile; a named Static Switch is a checkbox
  (`set_material_graph_static_switch`) whose change recompiles. Scalar parameters take Slider Min / Max
  (`find_material_parameter_slider`). The instance block lists the graph's parameters and texture nodes
  (`inspect_graph_overrides`).
- The Material Graph window (Windows > Material Graph; double-click a `.mat`, or Open in Material Graph in its
  inspector) saves every finished edit; values show in the scene at once, new code after the
  shader compiles. Previews: every node shows a swatch and the side pane a 3D preview, drawn with shaders the
  window compiles in the background for the editor's renderer (`material_graph_previews`,
  `material_graph_scene_preview`; swatches compile with `is_preview`, `evaluate_preview`, main
  `fs_material_graph_preview.sh`). A node's context menu hides its swatch (`"preview_hidden": true`).

Flow and reuse nodes: Static Switch (compile-time branch), Named Reroute / Usage (the compiler links the usage's
hidden input), Custom (user code as a function, `material_setting_kind::code`), Triplanar Sample
(`mg_triplanar`). Conditions are floats (1 / 0): If, Compare, Branch; Discard nodes are pixel-stage roots
(`mg_discard_if`) that mask like the Opacity Mask (shadow casters clip too; a GI card capture keeps every texel).
Material functions are `.mgraph` files of Function Input / Output nodes called by Material Function nodes: the
compiler flattens calls (`expand_function_calls`) and the compiled material keeps copies
(`graph_material::copy_functions`), since a game ships no `.mgraph`.

Node code: most nodes are an expression template; `width_expressions` pick a function by the width of the first
dynamic input (Random's hashes, Sphere Mask's distance); `is_pixel_only` nodes (derivatives, shapes, Parallax
Occlusion, Normal From Height) cannot feed the vertex stage. Color Ramp's stops are hidden value-only inputs
`color<k>` / `position<k>` the panel's ramp edits (`draw_color_ramp`). Material Attributes are `MaterialSurface`
values (`mg_make_attributes`, `mg_blend_attributes`); a Surface Output with Material Attributes linked starts from
them and the channels linked besides replace theirs.

World Position Offset (Surface Output `world_position_offset`, setting `max_world_position_offset`) and Vertex
Interpolators: the compiler emits what they read again as `evaluate_vertex` (`emit_vertex_root` per target, taken
back when it reads a node a vertex cannot run) in a generated vertex shader (`result.vertex_shader`, with the
G-buffer and their `*_material` variants, `velocity_*` and `position_only*` variants for the editor's picking and outline,
`graph_material_programs::get_position_only_variant`), stored as `vertex_variants` in the same compiled file and set
with `graph_material::set_vertex_shader`. Shadows use the graph's own casters (`draws_own_shadow`); an animated
offset keeps the shadow live and the mesh in the velocity pass; bounds grow by Max Offset
(`model_component::grow_world_bounds_by_offsets`). On foliage the `velocity_foliage` variants draw a plant's offset
into the velocity pass, a type whose shadow animates (`is_shadow_animated`) moves in the near shadows when it reaches
no farther than `FOLIAGE_SHADOW_SWAY_MAX_REACH` (a larger one casts the cached still shadow), and the cull spheres grow
by Max Offset in metres (`foliage_select_type::offset_margin`).

## Procedures

- Add a node type: one entry in `material_graph_library.cpp` (pins, settings, code template); suite "material
  graphs" compiles a graph using every node type with shaderc on every renderer.
- Create a material in code: `asset_actions::create_material` (`editor/editor/assets/asset_actions.cpp`:
  `get_asset_from_instance<material>(key, make_standard_material({}))`, then `asset_writer::atomic_save_to_file`);
  Content Browser Create > Material makes the Standard graph, Create > Material Graph a starter graph
  (`create_material_graph`). Inspector edits save on `edit_finished` (`inspector_asset_handle_material`).
- Write a graph by hand: a `.mat` is `{"material": {"polymorphic_id": 2147483649, "polymorphic_name":
  "graph_material", "ptr_wrapper": {"id": 2147483649, "data": {"graph": {"nodes": [...]}}}}}`; each node
  `{"id", "type", "inputs": [{"pin", "link" | "value"}], "settings": [{"name", "value"}]}`; a link is
  `"node_id.output_pin"` on the input it feeds, `"node.pin.r"` picks components, an input entry `"base_color.g"`
  feeds one component; a texture node takes `"texture_key": "app:/..."`; leave positions out (the editor lays the
  graph out). `.mgraph` files hold `{"material_graph": {...}}`, open as untitled graphs, and paste into the window
  with Ctrl+V (one bringing a `surface_output` wires the graph's own output). Examples:
  `editor_data/data/material_graphs/examples/`.
- Edit materials, slots and instances through MCP: the editor's `material-graphs` guide (above).

## Verify

- Suite "material graphs" (slow: shaderc per example and renderer) for the model, compiler, node library and
  shader side; "material instances" for overrides, batching and `pbr_material` loads; "render change" for property
  traits; "eshader files" after editing a `material_graph/*.sh` include.
- A change of the particle main, the particle variants or the Standard particle materials: compare captures of an
  old-format scene before and after with play mode paused and `play_skip_frame` (fixed-seed emitters then stand at
  the same state in every run), on each backend and with `--gfx-disable=vertex_storage_buffers`.
- Live in an editor: change a parameter (no recompile, the scene updates), pick a texture (no recompile), toggle a
  Static Switch (recompiles), override a value on one entity and confirm the draw count stays (registers 0..3),
  enter and leave play mode with the graph window open.

## Entry points

| Purpose | Path |
|---------|------|
| Graph model, ids, links, copy/paste | `engine/engine/rendering/material_graph/material_graph.h` |
| Node library | `engine/engine/rendering/material_graph/material_graph_library.cpp` |
| Compiler: graph to shader, diagnostics, limits | `engine/engine/rendering/material_graph/material_graph_compiler.h` |
| The material type, binding, programs | `engine/engine/rendering/material_graph/graph_material.h`, `engine/engine/rendering/material_graph/graph_material_programs.h` |
| Standard graph, property table, `pbr_material` upgrade | `engine/engine/rendering/material_graph/standard_material.h` |
| Instances and slots | `engine/engine/rendering/material_instance.h`, `engine/engine/rendering/model.h` |
| JSON format | `engine/engine/meta/rendering/material_graph.hpp`, `engine/engine/meta/rendering/graph_material.hpp` |
| Shader side | `engine_data/data/shaders/material_graph/material_graph.sh`, `engine_data/data/shaders/material_graph/fs_material_graph_gbuffer.sh` |
| Editor window, previews | `editor/editor/hub/panels/material_graph_panel/material_graph_panel.h` |
| Engine default materials | `engine_data/data/materials/standard.mat`, `engine_data/data/materials/fallback.mat` |
| Particle materials: generator, shipped files, main | `engine/engine/rendering/material_graph/particle_material.h`, `engine_data/data/materials/particles/`, `engine_data/data/shaders/material_graph/fs_material_graph_particle.sh` |
| Inspector, create actions | `editor/editor/hub/panels/inspector_panel/inspectors/inspector_assets.cpp`, `editor/editor/assets/asset_actions.cpp` |
| MCP tool code | `editor/editor/system/mcp/mcp_tools_materials.cpp`, `editor/editor/system/mcp/mcp_material_utils.h` |
