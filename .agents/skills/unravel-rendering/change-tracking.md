# Render change tracking and shadow map caching

How caches learn what changed (`engine/engine/rendering/render_change.h`), the shadow map cache that reads it
(`shadowmap_generator`, `engine/engine/rendering/shadow.cpp`), and the packed records models are culled and drawn from, with
the index that finds them by place. GI captures read the same feed ([gi.md](gi.md)).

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
  what the camera and the lights cull it by (`model_cull_record`), and of what drawing it reads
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
- `get_current` writes the records again when they were retired after the walk (`model_render_records::retire`: a model or
  an activation came or went, a model was edited) or no walk ran this frame. A setter that changes what a record copies
  calls `model_component::touch`, which retires them. A layer or a transform changed after the walk
  shows in the next frame, as bounds do.
- A model outside the view keeps the level of detail it was last drawn with. `model_component::update_view_lod` gives one
  that comes back its level at once, without a fade.

## The index of the models' boxes

- `model_render_records::get_index` is a `spatial::box_index` (`engine/core/spatial/box_index.h`) over the
  `world_bounds` of every record. What looks for the models in a place (a view, a light's reach, a ray) queries it with a
  test of a box and opens the records of the slots it gets; it never loops over every record. What needs every model (the
  statistics) does loop.
- The test must turn down every box inside one it turns down. It sees the boxes of groups as well as those of models, so
  it decides by the box alone: layers, casting and size are read from the record afterwards. A `spatial::group_test` also
  says when a whole group gets one answer, so that its members are not tested.
- Hits come in the order of the slots, whatever order the index keeps the boxes in. Shadow map keys and batches depend on
  the order of the models, so a structure that replaces the blocks inside `box_index` keeps that.
- The walk gives every box again each frame, so nothing reports a move and a query is right at once. The order of the
  boxes only decides the cost: when groups have grown apart, `finish_pass` gives the threader's pool the index's upkeep
  (`box_index::start_upkeep`), and a later walk takes the order that finds. No frame waits for it.
- A model whose bounds are not measured yet is in no query.
- A light's casters come from one query with `shadowmap_generator::make_caster_test`, which gives each its views
  (`shadow_visibility_data::view_mask`): those that hold still first, then the ones that may move, then the instanced
  sources.

## Shadow map caching

`graphics.shadow_map_caching`: a spot or point light's map, or a cascade of the sun, renders again only when its
key changes.

- Every input of a map reaches a key: `compute_view_settings_key` (epoch, map size, light type and implementation,
  view and projection matrices, a local light's radius, atlas placement serial) or `compute_caster_facts` (entity, LOD, the
  model's last change in `render_interest::shadow_caster`, which a loaded or reloaded mesh moves). A new per-object
  input goes through render change tracking; a global one calls `shadow::invalidate_cached_maps()` (the renderer does at
  play start, play end and return to foreground). Whether casters draw from clusters is in the settings key. When clusters that a
  light waited for are ready (`shadowmap_generator::update_asked_clusters`, which also keeps the clusters of kept maps in the
  store), its casters are collected again: of a cascade only the part that what waited covers is drawn anew, a local light's maps
  are drawn whole.
- An atlas tile placed again, even on the same square, has a new placement serial: another light may have drawn
  there in between.
- A cascade's key takes the number of what it is held for (`held_cascade::serial`), never its casters: `held_casters` remembers what
  the kept cascades hold of each caster, and one that changed, came or went has only the tiles it covered and covers
  (`raster_tiles`) drawn anew ([sun-shadows.md](sun-shadows.md)). Local lights key on caster facts alone. Nothing in a cascade's caster test may follow the camera frame by frame, or a turning camera
  draws every cascade anew: it tests a view wider than the camera's (`held_view.h`) and what the cascade leaves to the one before
  it, both held with its crop ([sun-shadows.md](sun-shadows.md)).
- A model whose box reaches a view of a light is marked rendered even when none of its parts do. Unmarked, its parts' boxes go out of
  date, all of them are drawn then, and it comes and goes every other frame.
- Static copy: a local light in the atlas with moving casters in reach restores the casters that hold still from a
  copy (`shadow_atlas::get_static_frame_buffer`, `fs_shadowmaps_restore.eshader`) and draws only the movers. A caster
  is a mover while its last change in `render_interest::shadow_caster` `is_settling` over `MOVER_SETTLE_FRAMES`.
- Shadow caster culling: `compute_shadow_view_mask` (`shadow_caster_view.h`) is the one owner of which views a caster reaches,
  at model and submesh level. Each view (`shadow_caster_view`) turns down what its frustum misses, what lies whole in the part it
  leaves out (the nested-cascade rule the receiver's cascade selection depends on) and, for the sun, a caster whose shadow cannot
  reach the camera's view; `shadow_reach` turns down first what lies outside the sphere of what a local light lights.

## Verify

- Suites "render change", "shadow caching", "shadow atlas", "render culling", "model culling",
  "model draw records", "box index".
- Caching on vs off on a paused frame: the captures match. In a parked scene the cache renders nothing new: a
  detector that fires every frame there is a broken key (padding bytes in a hash, a write of an equal value).
