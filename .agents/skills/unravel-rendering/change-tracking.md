# Render change tracking and shadow map caching

How caches learn what changed (`engine/engine/rendering/render_change.h`), the shadow map cache that reads it
(`shadowmap_generator`, `engine/engine/rendering/shadow.cpp`), and the packed records models are culled and drawn from. GI
captures read the same feed ([gi.md](gi.md)).

## Render change tracking

- `render_change` aspects: object (placement, pose, geometry, membership) and material (coverage, sidedness,
  albedo, normal, specular, occlusion, emission). A consumer reads only its `render_interest` mask
  (`shadow_caster`, `gi_card_capture`, `gi_card_direct`).
- Materials: `material_property_id` with `get_material_property_traits` (`material.h`) is the single table of each
  property's aspects and whether it is per instance; the reflection attributes "material_property" and
  "per_instance" come from it (`make_material_property_attributes`). Setters compare first and call
  `mark_changed`; `get_revision(mask)`, `get_state_revision(mask)` and `get_instance_values_revision(mask)` sum
  only the asked aspects. Texture content (`asset_handle::version`) enters through `get_content_version(mask)` /
  `add_change_keys`. Graph parameters carry the aspects their Surface Output channels feed (skill
  `unravel-materials`).
- Models: `model_system` writes `model_component::get_change_stamps()` once per frame (the last frame of each
  aspect). Inputs: the transform's `dirty_ids::render_change` slot (placement), `update_armature` (pose, only when
  matrices or mapping differ), `touch(reasons)` from the component setters, the LOD mesh identities and the
  material change keys. `set_model` diffs the swap (`model::get_changes_from`), so a whole-model override stamps
  only the aspects that moved.
- Transform and pose setters compare exactly before dirtying: a write of the same value marks nothing.
- Adding a material property: the enum value and its traits row, its reflection attributes wrapped, `mark_changed`
  from the setter. Suite "render change" fails a reflected property without traits.
- Adding a consumer: define its `render_interest` mask and read `get_last_change(mask)` / `has_changed_since`, with
  `is_settling` for a change that is recent, or key a per-material cache on `get_revision(mask)`.
- An input that reaches no setter (a new input outside the component) must `touch` the model component; a global
  change (settings, a whole-scene event) invalidates the consumers directly.

## Render records

- `model_render_records` (`engine/engine/rendering/model_render_records.h`, in the registry context) holds a small copy of
  what the camera cull and the caster scans read of each model (`model_cull_record`), and of what drawing it reads
  (`model_draw_record`, `model_draw_parts`). `model_system::on_frame_before_render` writes every one of them once a frame,
  so no setter reports to them. The culls read the records and open a component only for a model they keep.
- A model that is one rigid submesh in one place at every level of detail has a draw record. Every other one has parts, a
  `model_draw_part` for each submesh in each place, by level where the levels differ in more than their triangles.
- What a model consists of is said once, by `for_each_draw_place` and `collect_draw_parts`
  (`engine/engine/rendering/model_draw_parts.h`): the records, `model::submit`, vertex pulling and the GI placements all
  go through them. Which of the parts a view draws, and at which level, is `model_part_view`.
- A pass opens a model with `model_render_records::open`, which waits for what is still loading and hands out a
  `drawn_model`: `pick_ways` says what goes into batches and what is drawn alone, `for_each_drawn` and `for_each_cast` list
  its draws. A model may draw both ways: with only the batching of skinned meshes on, its skinned submeshes are batched and
  its rigid ones drawn alone, so `draws_alone` does not mean that no batch takes anything (`draws_batched`).
- What no batch takes (a morphed model, or batching switched off) is drawn from the component by `model::submit`. The
  G-buffer lists those models (`lone_models_`), and the velocity pass draws the ones that move from that list.
- A new input of a batch key or of an instance goes into `model_draw_material` or `model_draw`, and into the suite "model
  draw records".
- The mesh and the materials there are pointers that are only compared (`batch_key_view`), never followed: they count no
  reference. A new batch takes its references from the component (`drawn_model::make_batch_key`). A draw record copies its
  matrix; a part points at its matrix in the component's pose, which only the walk writes.
- Parts are kept while what they were made from stands (`model_parts_source`, `are_meshes_current`). A new input of a part
  joins one of them. What a material decides is read again in every pass.
- The mark of a rendered model waits in its record (`mark_rendered`). Code that asks a model component whether it was drawn
  (`was_used_last_frame`) before the walk calls `model_render_records::hand_over_mark` for it first, as the animations do.
- A new input of a cull is a field of `model_cull_record`, filled in `model_render_records::write`. A cull that opens the
  component to turn a model down brings back a wait for memory per model.
- `get_current` writes the records again when `shadow_caster_revision` moved after the walk or no walk ran this frame. A
  setter that changes what a record copies calls `model_component::touch`. A layer or a transform changed after the walk
  shows in the next frame, as bounds do.
- A model outside the view keeps the level of detail it was last drawn with. `model_component::update_view_lod` gives one
  that comes back its level at once, without a fade.

## Shadow map caching

`graphics.shadow_map_caching`: a spot or point light's map, or a cascade of the sun, renders again only when its
key changes.

- Every input of a map reaches a key: `compute_view_settings_key` (epoch, map size, light type and implementation,
  view and projection matrices, atlas placement serial) or `compute_caster_facts` (entity, LOD, the
  model's last change in `render_interest::shadow_caster`, which a loaded or reloaded mesh moves). A new per-object
  input goes through render change tracking; a global one calls `shadow::invalidate_cached_maps()` (the renderer does at
  play start, play end and return to foreground).
- An atlas tile placed again, even on the same square, has a new placement serial: another light may have drawn
  there in between.
- The sun's reach test follows the camera per submesh, so its cascade keys also take the collected batches'
  content hash; local lights key on caster facts alone.
- Static copy: a local light in the atlas with moving casters in reach restores the casters that hold still from a
  depth-only copy (`shadow_atlas::get_static_frame_buffer`; `fs_shadowmaps_restore.eshader` rebuilds the R32F
  colour from depth, inverse-z only) and draws only the movers. A caster is a mover while its last change in
  `render_interest::shadow_caster` `is_settling` over `MOVER_SETTLE_FRAMES`.
- Shadow caster culling: `compute_shadow_view_mask` (`model.h`) is the one owner of which views a caster reaches,
  at model and submesh level; the mask ends at the first cascade fully containing the caster (the nested-cascade
  rule the receiver's cascade selection depends on), and the sun's `shadow_reach` gate rejects casters whose
  shadow cannot reach the view.

## Verify

- Suites "render change", "shadow caching", "shadow atlas", "render culling", "model culling",
  "model draw records".
- Caching on vs off on a paused frame: the captures match. In a parked scene the cache renders nothing new: a
  detector that fires every frame there is a broken key (padding bytes in a hash, a write of an equal value).
