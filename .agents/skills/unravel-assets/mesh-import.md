# Mesh import

Contracts of the mesh compile (`editor/core/asset_compiler/importers/mesh_importer.cpp`,
`editor/core/asset_compiler/importers/mesh/`) and of what it generates. General compile rules: [SKILL.md](SKILL.md).
Normal maps of a model: [texture-import.md](texture-import.md).

## Reading the file

- assimp's logger is one process-wide object whose mutexes are compiled out (`ASSIMP_BUILD_SINGLETHREADED` is forced in
  assimp's `defs.h`), while mesh compiles run in parallel. Never create, set or kill `Assimp::DefaultLogger` around an
  import. Logs per import need one custom `Assimp::Logger` set once at startup (`set(nullptr)` at shutdown, never
  `kill`) that routes to a `thread_local` sink, which pool workers such as the texture jobs do not inherit.
- The importer drops faces and bone weights that index past `mNumVertices` (with a warning) and skips node mesh indices
  past the scene's meshes. Keep both checks in any new geometry path (`mesh_import_geometry.cpp`).
- A file without meshes (animation-only, or Import Meshes off) compiles its clips and materials and an empty model,
  which loads.
- What a model takes from the project's defaults (`mesh_defaults.h`) goes into its manifest's compile parameters only where
  it differs from the engine's own default, so a model compiled before such a setting existed stays current. A
  model that only such a parameter changed for is written again without an import (`update_min_cluster_triangles`).
- A change to the mesh compile output (geometry, LODs, SDF bake, cards, skin) bumps `ex::get_format_version<mesh>()`, or
  projects keep the old one; the comment there lists what each version changed.

## Vertices, skin and LODs

- Every mesh vertex is `gfx::mesh_vertex`: it always holds a vertex colour (white when the file has none) and a second
  UV set (a copy of the first), because bgfx gives a shader no default for a missing attribute. The mesh records which
  the file had (`load_data::has_vertex_colors`, `uv_set_count`), and LOD simplification weighs them only then.
- Import Vertex Colors off removes the colours in assimp (`aiComponent_COLORS`). A glTF material used by a mesh with
  `COLOR_0` imports with the Standard surface's `multiply_vertex_color` on, the specification's meaning; FBX and OBJ
  materials leave it off.
- One draw takes at most `gfx::get_max_blend_transforms()` bones. `mesh::apply_skin_to_load_data`
  (`engine/engine/rendering/mesh.cpp`) builds a palette per submesh, splits a submesh whose faces reach more bones, and
  keeps each vertex's four strongest weights scaled to sum to one. Skin and palette changes go through it, and it runs
  before LODs and fields are generated. A limit is checked against the palette index, never the global bone index.
- Generated LODs (`mesh::generate_lods_for_load_data`) keep open edges locked, prune pieces below a level's error unless
  that loses over 10 % of a submesh's area, retry a submesh that stalls over its budget with collapses across attribute
  seams (meshopt Permissive), and skip a level that is not 2 % smaller. Import option Preserve Area drops and grows leaf
  cards (vertex copies after the mesh's own vertices).
- Generated LODs preserve the shape as much as possible (user rule): a change to their error limits is judged by the
  outline and the surface at the sizes the levels take over, against full detail, before the triangles it saves.
- A level draws from its own screen size (the share of the view's height, as a diameter) down to the next level's.
  `resolve_lod_screen_sizes` (`engine/engine/rendering/lod_screen_sizes.h`) gives models and Foliage Types their sizes:
  the list set on them, and where it ends the default steps, or a larger size where nobody sees that the level is not full
  detail (`mesh::get_lod_unseen_sizes`), so a level never takes over later than its step. Three errors stored with the
  level decide that size. Two are distances from full detail, measured both ways once the levels are built
  (`measure_lod_shape_errors`): the largest stays under a pixel, which catches lost pieces, and the one all but a hundredth
  of the points keep within under a third of one, since light shows a surface that leans before one that moved. The third
  is the simplifier's own, a mean that weighs normals and texture coordinates too, under a pixel. A level that dropped leaf
  cards stores that one as infinite and so keeps its step. All are measured on the still mesh, so what bends (bones, morph
  targets, wind, World Position Offset) keeps the steps too: code that picks levels asks `model::get_lod_unseen_sizes` or
  `get_foliage_lod_unseen_sizes`, not the mesh.

## Morph targets

- Assimp's anim meshes import as sparse deltas merged by name across the file's meshes
  (`engine/engine/rendering/morph_targets.h`, `mesh_import_morphs.cpp`).
- Assimp welds by the base vertex alone, so before post-processing every vertex of a mesh with targets gets a morph
  signature in its first free texture coordinate set (a closed mouth's lips stay apart). `remove_morph_signatures` finds
  it by its mark afterwards, whichever set post-processing moved it to.
- Only ConvertToLH, Scale, SortByPType and JoinVertices keep anim meshes in step: a new post-process step must too, or
  the deltas index the wrong vertices. Optimize Meshes and Split Large Meshes drop anim meshes and are skipped for such
  a file. The bind-space correction moves anim meshes with their mesh, and the skin split copies a morphed vertex's
  deltas to its copies (`add_morph_vertex_copies`).
- An FBX blend shape channel with in-between shapes shows as consecutive anim meshes sharing the channel's current
  percentage as their weight (a one-shape channel has weight 1), and FBX morph keys index channels. The importer keeps
  each run's last (full) shape and maps keys through it (`get_morph_channel_shapes`); two adjacent in-between channels
  at the same percentage merge. glTF keys index targets, and only glTF's `mWeight` is a default weight.
- An exporter that writes a shape's normals as zero deltas gives assimp shape normals equal to the rest ones: Morph
  Normals Import calculates a target's normals when none of the file's turn.
- A clip's file keeps its morph curves; `compile<animation_clip>` adds the import settings' curves over them by name
  instead of replacing the list.

## Materials

- A model's default materials are generated by-products named `<model stem>_<material>.mat` beside the model
  (`get_default_material_path`, `asset_compiler.cpp`); their rules are the generated-file gotchas in
  [SKILL.md](SKILL.md).
- A texture the file names at a path that holds no file is looked for by its file name (`texture_search`,
  `mesh_texture_search.h`): the model's own folder tree, then the texture folders beside each folder above it. Never
  widen that to the whole project: another model's `diffuse.png` would win. A name of map words alone
  (`MAP_NAME_WORDS`) counts only in folders that may be the model's.
- A texture found by name may be anyone's (`imported_texture::is_found_by_name`), so an import deletes nothing beside it.
- The textures it still lacks go into a list beside the compiled model (`get_missing_textures_file`,
  `asset_compiler.h`), written before the compiled file so a reader of a reloaded model finds its own list. The
  Inspector's banner, `assets_get_mesh_info` and audit rule `mesh.missing_texture` read it with
  `read_missing_textures`; it never ships (`is_editor_only_compiled_file`).
- Neither changes the mesh's format version: a model imported before gets both at its next Reimport.

## Verify

- Suites "mesh import heuristics", "mesh skinning", "mesh lods", "morph targets", "vertex attributes" and "mesh shapes"
  (`--bench` compiles every built-in shape and compares each field with the run-time bake).
- An importer refactor keeps the output byte for byte: run `--suite "mesh import corpus digest"` with
  `UNRAVEL_MESH_IMPORT_CORPUS=<list>` on the build before and after the change and diff the two digests (unset, the
  suite is skipped).
