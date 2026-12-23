# Graph compiler and node library

Contracts of `material_graph_compiler.cpp`, `material_graph_library.cpp` and the shader side they generate for
(`engine_data/data/shaders/material_graph/`). Blend Modes: [translucent-surfaces.md](translucent-surfaces.md). Particle
variants: [particle-materials.md](particle-materials.md).

## Generated code

- The generated shader writes the Surface Output's defines (`MATERIAL_TWO_SIDED`, `MATERIAL_OPACITY_MASK`,
  `MATERIAL_SPECULAR_WORKFLOW`, ...) before its includes: `material_graph.sh` and the mains test them with `#if`.
- Generated code and the helpers in `material_graph.sh` compile for FXC, ANGLE and Tint too. Their traps (loop
  variables, `inout` structs, early returns before texture reads or derivatives, constants that fold to infinity) are in
  skill `unravel-rendering`, shader-change.md and gpu-features.md.
- Most nodes are an expression template. `width_expressions` pick a function by the width of the first dynamic input
  (Random's hashes, Sphere Mask's distance); `is_pixel_only` nodes (derivatives, shapes, Parallax Occlusion, Normal From
  Height) cannot feed the vertex stage. Color Ramp's stops are hidden value-only inputs `color<k>` / `position<k>` that
  the panel's ramp edits (`draw_color_ramp`).
- Textures and Material Attributes are values that are no numbers (`is_material_value_numeric`): they pass through
  reroutes, Static Switches, function inputs and calls and into Custom, never into math. A texture value is a sampler
  name written where it is read (GLSL has no sampler variables); a texture node reads the provider its Texture input
  reaches (`find_texture_provider`), which holds the sampler. Address and Filter are bound, not compiled:
  `has_same_material_graph_code` drops them.
- Material Attributes are `MaterialSurface` values (`mg_make_attributes`, `mg_blend_attributes`). A Surface Output with
  Material Attributes linked starts from them, and the channels linked besides replace theirs.
- A pin with a Low quality default (`material_pin_def::has_low_quality_default`) reads it at Low Material Quality while
  the graph leaves it at its default value (compared over the pin's width): a graph keeps the cost on phones and the web
  only by linking a constant.

## Flow and reuse nodes

- Static Switch is a compile-time branch; for a Named Reroute Usage the compiler links the usage's hidden input; Custom
  is user code as a function (`material_setting_kind::code`).
- Conditions are floats (1 / 0): If, Compare, Branch. Discard nodes are pixel-stage roots (`mg_discard_if`) that mask
  like the Opacity Mask: shadow casters clip too, and a GI card capture keeps every texel.
- Material functions are `.mgraph` files of Function Input / Output nodes called by Material Function nodes. The
  compiler flattens calls (`expand_function_calls`), and the compiled material keeps copies
  (`graph_material::copy_functions`), since a game ships no `.mgraph`.

## Vertex stage

- World Position Offset hooks into the shared G-buffer and velocity mains (`deferred_geom/vs_deferred_geom.sh`,
  `velocity/vs_velocity.sh`, one `MATERIAL_WORLD_POSITION_OFFSET` hook each). Their position math stays identical for
  the velocity pass's EQUAL depth test: change both or neither.
- What World Position Offset (Surface Output `world_position_offset`, setting `max_world_position_offset`) and Vertex
  Interpolators read is emitted again as `evaluate_vertex` (`emit_vertex_root` per target, taken back when it reads a
  node a vertex cannot run) in a generated vertex shader (`result.vertex_shader`), stored as `vertex_variants` in the
  same compiled file and set with `graph_material::set_vertex_shader`. Its `position_only*` variants serve the editor's
  picking and outline (`graph_material_programs::get_position_only_variant`).
- A graph with an offset casts with its own shadow casters (`draws_own_shadow`). An animated offset keeps the shadow
  live and the mesh in the velocity pass, and bounds grow by Max Offset
  (`model_component::grow_world_bounds_by_offsets`).
- On foliage the `velocity_foliage` variants draw a plant's offset into the velocity pass, and the cull spheres grow by
  Max Offset in metres (`foliage_select_type::offset_margin`). A type whose shadow animates (`is_shadow_animated`) moves
  in the near shadows when it reaches no farther than `FOLIAGE_SHADOW_SWAY_MAX_REACH`; a larger one casts the cached
  still shadow.
- A graph whose pixels read the object's transform (`MATERIAL_OBJECT_DATA`), Vertex Interpolators
  (`MATERIAL_INTERPOLATORS`), the vertex color (`MATERIAL_VERTEX_COLOR`) or the second UV set (`MATERIAL_UV1`, Texture
  Coordinate's UV Index) has a vertex shader of its own without any offset, and its draws need it
  (`graph_material::reads_vertex_outputs`: no fallback to `vs_deferred_geom`, whose varyings differ). The generated
  vertex shader declares `a_color0` / `a_texcoord1` only where a stage reads them (`MATERIAL_*_ATTRIBUTE`), and each one
  read takes an interpolator from the varying budget.
- `MaterialInputs::color0` and `uv1` are white and a copy of `uv0` wherever no varying carries them (decals,
  post-process, previews, graphs that do not read them); every main sets them (`mg_set_vertex_attribute_inputs`).

## Domains, decals and post-process

- Each domain's generated shader includes its own main (`fs_material_graph_gbuffer.sh`, `fs_material_graph_decal.sh`,
  `fs_material_graph_post.sh`) and takes as many textures as that main leaves stages for
  (`get_material_graph_max_textures`). A node's `domains` mask says where it works; one of another domain is an error
  and reads its default.
- A decal's texture reads take their mips from the surface (neighbour depths), not the screen quads: a read at a UV
  computed from the decal's inputs re-evaluates that UV at the neighbours (`mg_decal_uv_<node>`), others fall back to
  the screen's gradients. Scene Texture reads the decal's receiver, never the scene color (lighting has not run).
- Run Where Mask and Scene Texture Custom Mask / Custom Depth set the `material_scene_texture_custom_*` bits; the
  pipeline draws the post-process mask only while a run's materials have them (`run_post_process_mask_pass`).

## Terrain and foliage

- Terrain Layers, Terrain Layer Weight and Terrain Coordinates are drawn only by a terrain (`MATERIAL_TERRAIN_LAYERS`,
  decided by the compiler's `TERRAIN_LAYERS_CODES`). A layer's tiling (rotation, break up, far size) is two vec4 per
  layer in `u_terrain_layer_params` (`make_terrain_layer_params`), read in `mg_terrain_layer_read`.
- Terrain Surface and Height Above Terrain are a mesh's (`MATERIAL_TERRAIN_BLEND`), bound by
  `deferred::submit_graph_material` through `terrain_renderer::bind_blend`, with stand-ins where there is no terrain:
  every declared texture is bound.
- Both take texture stages from the graph (`MATERIAL_GRAPH_MAX_TERRAIN_TEXTURES`,
  `MATERIAL_GRAPH_MAX_TERRAIN_BLEND_TEXTURES`). Neither define reaches a translucent, particle or preview shader, nor
  the vertex stage (the code reads derivatives), and a graph with either casts the default shadow: the shadow passes
  bind no terrain. Their uniforms are made at pipeline init, before any graph program: OpenGL links only uniforms that
  exist.
- Texture-array reads with explicit derivatives live in `mg_terrain.sh` (`mg_terrain_texture_grad`): `bgfx_shader.sh` is
  overwritten from bgfx on every build.
- The "foliage" variant reads the ground map at the first stage the graph's own textures leave free
  (`graph_material::get_foliage_ground_stage`). A graph that leaves none has no such variant, and its plants draw the
  default one.

## Verify

- Suite "material graphs" compiles a graph using every node type with shaderc on every renderer; "decals" and
  "post process materials" cover their domains.
