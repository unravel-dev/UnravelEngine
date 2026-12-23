# Particle materials

How particle emitters draw material graphs, and the Standard particle materials the engine ships. The particle pass,
kernels and lighting: skill `unravel-rendering`. What an author sets on such a graph:
`editor_data/data/mcp/skills/material-graphs.md` (`particle_use`).

## Drawing

- Every sprite, trail and ribbon batch is a Surface material with Particle Use (`MATERIAL_PARTICLE_USE_SETTING`, which
  applies with a Blend Mode of the translucency pass), drawn by `particles/vs_particle.eshader`'s `graph` variants with
  the material's `particle` / `particle_unlit` / `particle_velocity` fragment variants (`fs_material_graph_particle.sh`,
  `mg_particle.sh`, `particles/particle_shading.sh`). An emitter without a material, or with one that cannot draw
  particles (`particle_emitter_component::has_unusable_material`), draws `DEFAULT_PARTICLE_MATERIAL_KEY`.
- The emitter's Lighting decides how a lit material is lit: Unlit draws `particle_unlit` (Base Color is light the
  particle gives off), Volumetric and Surface draw `particle` with the `graph_lit` vertex variant. A material whose
  Shading Model is Unlit has no `particle_unlit` variant and is never lit.
- The Normal channel is in the quad's frame. Left unlinked (`MATERIAL_NORMAL_LINKED` absent) a lit particle shades as a
  sphere, and Refraction bends nothing in any variant, whatever the emitter's Lighting.
- A lit particle material is matte unless its graph sets Roughness or Metallic (Specular or Glossiness in that workflow)
  on the output or on the Make Material Attributes it reads: `is_output_reflectance_given` then defines
  `MATERIAL_PARTICLE_SPECULAR` (`fs_material_graph_particle.sh` says what it adds). The shipped particle materials set
  neither.

## Contracts

- A particle draw leaves a graph fewer texture stages than a mesh draw (`get_material_graph_particle_max_textures`, one
  fewer with a Scene Color read), at the stages `get_material_graph_particle_texture_stage` gives; the generated shader
  declares each sampler at both stages under `#if MATERIAL_PARTICLE`. Those functions, `mg_particle.sh`'s
  `PARTICLE_SCENE_COLOR_STAGE`, `particle_gpu_schema.h` and the "material graphs" suite's stage checks change together.
- The particle varyings are one contract between `vs_particle.eshader`'s `[outputs]` and the compiler's
  `PARTICLE_SHADER_INPUTS`, by name and type. No varying of a material's mesh variants may have another type in
  `vs_particle.eshader` either: `gpu_program::find_refusal` compares the two files, not the two variants, and refuses
  the program.
- Emitters share a draw by what their materials bind (`graph_material::get_draw_hash`, `binds_same_draw`), not by
  material object: instances with the same overrides and materials of the same code can. The rest of the key is
  `is_same_particle_batch` (`engine/engine/rendering/pipeline/pipeline.cpp`): sort mode, primitive, backend and sort
  priority match too, and in the color passes also the blend and the resolution, with the emitters' Lighting Unlit. A
  lit emitter draws on its own, and a ribbon never shares.
- The loader's shader handles carry their material's key and no uid: tell a shader apart by its code's hash
  (`get_shader_hash`) and its loaded object (`asset_handle::version`), never by `uid()`.
- A ribbon's batch clamps the textures that read as their texture says (`material_draw::address_mask`).

## Shipped materials

- The Standard particle materials (`engine_data/data/materials/particles/`) are the output of
  `make_particle_material_graph` (`particle_material.h`) for each of `get_shipped_particle_surfaces`: a Translucent mask
  is the Premultiplied one, and Modulate has no normal map. After changing the generator, write them with
  `UNRAVEL_WRITE_PARTICLE_MATERIALS=1 unravel-tests --suite "material graphs"`; the suite fails while a file differs.
- Their texture nodes are named by `PARTICLE_TEXTURE_NAME` and `PARTICLE_NORMAL_MAP_NAME`, which an emitter overrides in
  its material instance, and filter trilinear: anisotropic filtering gains nothing on a quad that faces the camera.
- An emitter's look setters (`set_blend_mode`, `set_texture_mode`, `set_texture`, `set_normal_texture`) pick among the
  Standard particle materials and set instance overrides; a material of the project's own keeps its Blend Mode. Scenes
  saved with those keys load through the same setters (`load_legacy_look`), and prefab overrides of the old keys are
  restated on `render_material` and `material_overrides` (those properties' `replaces` attribute,
  `restate_replaced_overrides` in `prefab_component.cpp`).
- The material a new Line or Trail draws with (`engine_data/data/materials/strip.mat`) comes from
  `make_strip_material_graph` (`dynamic_geometry_material.h`) and is written by the same run. It is Dithered, so a
  color's alpha fades it smoothly and it casts no shadow: a rope that should cast takes an Opaque material.

## Verify

- Suites "material graphs" and "particle emitter desc".
- A change of the particle main, the particle variants or the Standard particle materials: compare captures of an
  old-format scene before and after with play mode paused and `play_skip_frame` (fixed-seed emitters then stand at the
  same state in every run), on each backend and with `--gfx-disable=vertex_storage_buffers`.
