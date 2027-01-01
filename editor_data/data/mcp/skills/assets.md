---
name: assets
title: Assets and materials
description: Finding assets, importing everything through assets_import_batch (files or whole model directories), moving / duplicating / deleting assets safely, import settings (texture compression, color space, mesh options), readiness, and shared material and physics material assets vs per-entity material instances.
order: 50
---
# Assets and materials

## Finding and resolving

- assets_find: search by type (a name from assets_list_types - texture,
  mesh, material, prefab, scene, audio_clip, animation_clip, ... - which covers
  every format of it, or one extension such as "png"), key prefix ("Models/" or
  "app:/data/Models/"), name_contains and protocol (app | engine | editor |
  all). Results are [{key, uid, type}] up to limit; truncated says more
  matched.
- assets_get_batch resolves key <-> uid; assets_get_mesh_info returns a mesh's
  local AABB (detail_bounds for its size and placement, bounds for every level
  culling tests), its vertex channels, its morph targets (name, default weight,
  vertices moved) and missing_textures, the textures its file names that the
  import did not find; assets_list_embedded_primitives lists the built-in meshes, which
  are the assets engine:/data/meshes/<name>.emesh.
- assets_create_folder makes folders in the data folder.
- assets_get_references_batch: what an asset uses and what uses it (scenes,
  prefabs, materials, UI documents, the project settings, script paths), read
  from the saved files as deploys follow them. Check used_by before deleting
  or replacing an asset.
- An asset an import wrote beside its source (a model's default materials)
  reports generated {is_edited, source} in assets_get_batch. Until it is
  edited every reimport rewrites it; once edited, reimports keep it.
  assets_reset_to_imported_batch discards the edits and reimports the source.

## Importing: always through assets_import_batch

The single import path for ALL assets. It copies absolute filesystem paths
(outside the project) into a folder of the data folder, then waits up to
wait_ms (default 15000; 0 does not wait) for the assets to load, each reported
with a state. Entries in paths may be:

- files, for self-contained assets (.glb, .fbx, textures, audio), or
- directories, imported recursively - use one directory per multi-file model
  (a .gltf with its .bin and texture files) so relative references stay
  intact.

A file imported over an existing one replaces it in place, under the id it has:
it reports ready once the reloaded asset has replaced the old one, so scene and
UI show the new content from then on. The old file, with its .meta, goes to a
batch of the project's trash: delete the new one, then assets_restore_deleted
brings the old one back. Files no asset type imports (a glTF's .bin, a license
.txt) are copied too and listed with asset:false.

A model whose file names textures at paths that do not exist (the artist's own
folders) still gets them when files of those names lie in the model's folder or
in a folder such as Textures beside it or above it. Import the textures first,
or import them later and call assets_reimport_batch on the model.
assets_get_mesh_info lists what is still missing.

Never copy files into the project's data directory yourself; stage downloads
outside the project and import them with the tool (it rejects paths already
inside the project).

## Moving, copying and deleting

- assets_move_batch [{from, to}] renames or moves files and folders as the
  Content Browser does: each asset keeps its id, so scenes, prefabs and
  materials that use it follow. A to that is a folder (or ends with /) takes
  from under its own name; a file's to may leave out the extension. A C# script
  whose class has the file's name is renamed along.
- assets_duplicate_batch copies files or folders next to themselves
  ("Name (0)"); each copy keeps the import settings under an id of its own. A
  C# script becomes Name1 with its class renamed along, and is refused when the
  file declares other types too. A folder's scripts stay out of its copy
  (left_out_scripts).
- assets_copy_to_project_batch [{asset, to}] copies an asset from any folder
  into the project with its import settings, under an id of its own. Assets the
  engine ships (engine:/...) are shared by every project and replaced by an
  update, so no tool and no editor window changes them: copy one into the
  project and edit the copy. The Inspector and the Material Graph window show
  such an asset read only and offer the same copy as Duplicate Into Project.
- assets_delete_batch is recoverable: the assets move, each with its .meta,
  into one batch of the project's trash (editor/trash).
  assets_restore_deleted {"trash":<batch>} puts them back with the same ids;
  without trash it lists the batches. Until restored, entities that used them
  hold empty references.

## Import settings

- assets_get_import_settings_batch {"keys":[...]} reads what the inspector's Import tab
  edits: textures (type, colorspace, generate_mipmaps, normal_y,
  quality.max_size, quality.compression, and platforms.desktop /
  platforms.android: is_overridden with the quality that platform compiles
  with instead), meshes (model, sdf, cards, animations, materials), animations
  (root_motion), audio (force_to_mono; compression: project_default follows
  the project settings' assets.audio.default_compression, or the deployed
  profile's override of it, normal_quality unless changed; changing it
  recompiles the project's clips it reaches; none keeps a WAV or FLAC as it is;
  low/normal/high_quality store it as
  Ogg Vorbis; OGG and MP3 always keep their bytes; platforms.desktop /
  platforms.android / platforms.web: is_overridden with the compression that
  platform compiles with instead, the editor using desktop's). "schemas" gives the
  enum names and ranges; a loaded texture also reports "texture": its compiled
  format, size and mips - the proof a change took.
- assets_set_import_settings_batch {"items":[{"key":"UI/atlas.png",
  "settings":{"quality":{"compression":"none"}}}]} writes the .meta and waits until
  the asset has been imported again. Partial objects merge into the current
  settings; an item with any rejected entry writes nothing.
- "project_default" follows the project's settings assets.texture
  (default_compression, default_max_size; settings_get {"group":"assets"}), or
  the deployed profile's override of them. Changing them recompiles the
  project's textures they reach in the editor; assets_recompile_textures
  (prefix, default app:/data; wait_ms to wait for each) compiles them again on
  demand.
- Models: model.min_cluster_triangles is the fewest triangles a submesh needs to
  be drawn from clusters while the setting graphics.cluster_rendering is on
  ("project_default", "triangles_0" for all of them, "triangles_256" to
  "triangles_16384"). Lower it for a model of many small submeshes that stands in
  a scene once or a few times, such as a building; models with many copies draw
  faster with it high, since copies drawn from clusters do not share a draw call.
  "project_default" follows the setting assets.mesh.default_min_cluster_triangles
  (triangles_4096), which every profile shares. Changing that one updates the models
  it reaches without importing them again.
- assets_reimport_batch imports keys again and waits until each has reloaded.
- In the editor, several textures, audio clips or meshes selected together
  (Content Browser ctrl-click, or selection_set {asset, "mode":"add"}) share one
  Import tab: Apply gives every selected asset the settings changed there, and
  each keeps the rest of its own. assets_set_import_settings_batch does the same
  for agents, item by item.
- The engine's and the editor's assets follow a new project's defaults, never
  the project's. Use compression "none" for UI atlases and pixel art that must
  stay exact, colorspace "srgb" for color maps, "linear" for data maps.
- colorspace "automatic" stores the values as they are. Putting such a texture
  into a color slot of a material (color_map, emissive_map, a texture node that
  feeds Base Color) with the material tools sets it to "srgb" once the material
  is saved; "srgb" and "linear" set by someone stay. A color texture still on
  automatic, a terrain layer's albedo too, looks pale: audit_run reports it (rule
  texture.color_read_as_data) and audit_fix sets it.
- A normal map is read with its green channel pointing up the image (the
  OpenGL and glTF convention), and a map made for DirectX, whose green points
  down, compiles turned over. normal_y says which the file is: "automatic"
  (the default) reads it from the file's name (wall_nor_gl.png,
  Wall_NormalDX.jpg) or its texels each time the texture compiles, "up" and
  "down" state it. Leave it on automatic unless a surface is lit wrongly. A
  model import sets up or down itself only for a map that reads differently by
  the texels the model draws than whole, and for a map that cannot tell its
  direction (detail that runs one way), which takes the one the model's other
  normal maps agree on. audit_run reports a normal map that
  still reads green down once compiled (rule texture.normal_green_down), and
  audit_fix sets its normal_y.
- Plants: model.lod_preserve_area keeps a crown's area in its far levels (a
  Foliage Type turns it on for its mesh), and model.canopy_normals (0 to 1)
  bends the normals of the leaf cards toward the rounded shape of the canopy
  they fill, so a crown lights as one mass with a lit and a shaded side
  (trees and bushes about 0.5 to 0.7; 0 keeps the file's normals). Both apply
  when the mesh imports again. Then bake the impostors of the types drawing
  it again (foliage_bake_impostor): until then their far plants draw the
  coarsest level.
  assets_get_mesh_info's canopy_bounds is the box the leaf cards fill (the
  whole mesh for a shrub or fern modelled without separate cards; none for a
  mesh without one, such as a mesh with bones or morph targets).

## Meshes for the global illumination

- Each submesh bakes a distance field of its own, and the GI traces it as a
  solid. A submesh that closes a shell around a space, such as the outer skin
  of a building, makes that whole space solid: rays that start inside find no
  cards, and the GI goes dark. Build rooms from closed slabs with thickness
  (floor, walls and ceiling, a submesh each), as modular pieces rather than
  one mesh.
- A submesh bakes 64 voxels along its longest side, at most 1 m each, unless
  sdf.target_voxel_size is set (in meters): a wall thinner than two voxels
  leaks light. Pieces of a few meters, or a smaller target_voxel_size, keep
  walls solid.
- To check: viewport_set_debug_view "gi_surface_cache" marks surfaces without
  cards in yellow. On the developer profile, gi_probe_sdf
  {"position":[x,y,z]} lists the fields around a point: a negative distance in
  open space means a field holds that space inside it.

## Readiness

- Skinned mesh imports generate .anim clip assets next to the source (one per
  take) - those keys feed the Animation component.
- Imports extract one .mat per source material ("[0] Name.mat" ...).
- Tools that create or import assets wait for them and report a state per key;
  assets_wait_ready_batch waits for any keys: ready, loading (still compiling
  at the deadline - wait again), failed (the compile failed, its errors
  listed, or the load produced no asset: read logs_get_recent), or
  missing (no such file - check the key). wait_ms 0 reports the state now.
  Heavy meshes take extra time for distance-field baking.

## Materials and physics materials: shared assets

- .mat and .phm files are SHARED assets: every entity using one changes when
  it changes. assets_list_properties {"type":"material"|"physics_material"}
  lists the properties with ranges; assets_get_properties_batch {"assets":[...]}
  reads them; assets_set_properties_batch {"items":[{"asset":..,
  "properties":{..}}]} writes them - every item is checked first, one rejected
  value writes nothing - and saves the files (save:false keeps the change in
  memory).
- assets_create_batch {"items":[{"type":"material","path":"Materials/Brass",
  "properties":{"base_color":[1,0.8,0.4,1],"metallic":1}}]} makes new ones
  (properties checked first; a rejected value creates nothing) and waits until
  they load. Assign a material with scene_create_batch material or
  scene_set_model_materials_batch; a physics material with the Physics
  component's material property.
- Per-entity tweaks use scene_set_model_material_instances_batch: the values
  become overrides in ONE entity's material instance (that slot only); every
  value it does not override keeps following the shared material, and no .mat
  file is written. Calls build on each other, undo puts the previous values
  back; scene_clear_model_material_instances_batch reverts every override.
- Colors and numbers are per instance: entities that override only those still
  draw in one instanced draw with the shared material's other users
  (shares_draw in the result). Overriding a texture, tiling or a mode gives the
  entity a draw of its own - give many entities the same look with a shared
  material instead.
- A material graph's parameters and texture nodes go by name in the same call:
  "parameters": {"tint": [1, 0, 0, 1], "roughness": 0.3} (a number or up to
  four numbers), "textures": {"albedo": "app:/textures/rust.png"} (node id to
  texture key, "" for the default texture); null reverts one. A parameter in
  the graph's first four registers keeps the shared draw; a texture, or any
  parameter of a graph whose Opacity Mask clips, does not. A name the graph
  lacks is an error and the item applies nothing.
- Useful emissive_intensity ranges: strips acting as area lights 25-35; small
  glowing props 5-10 (larger overwhelms bloom).

## Destructibles: a model cut into pieces

- A Destructible (.destructible) is a recipe: the model (a mesh) and how to
  cut it (pattern, pieces, seed, interior material ...). The asset compile
  cuts the model; nothing is cut at run time.
- assets_create_batch {"items":[{"type":"destructible","model":"Props/Crate.fbx"}]}
  makes one; without path it goes beside the model as
  "<model> Destructible.destructible". assets_list_properties
  {"type":"destructible"} lists the recipe (only the fields the pattern uses
  apply); assets_set_properties_batch writes it, saves the file and the
  compile cuts again.
- It is ready once its compile has cut the model: while the model has not
  compiled it waits, and assets_wait_ready_batch reports loading or failed
  (logs_get_recent says why). A closed (watertight) model cuts best: the
  compile warns about open edges.
- The Destructible component on the entity that draws the model breaks it in
  play (components skill, "Destructible"); physics_destruction reads and
  damages it.

## Do

- Import once, then reuse the imported keys everywhere (find them again with
  assets_find by prefix).
- Decide shared vs instance BEFORE editing: recoloring one prop means
  instances; retuning the look of a prop type means the shared asset.

## Do not

- Do not edit a shared .mat to tint a single entity - every instance changes.
- Do not re-import an asset that is already in the project to "refresh" it -
  use assets_reimport_batch on the existing key.
- Do not move or rename assets on disk yourself - assets_move_batch keeps their
  ids, a filesystem move outside the editor does not.
