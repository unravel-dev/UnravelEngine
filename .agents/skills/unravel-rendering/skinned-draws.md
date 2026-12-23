# Skinned draws

How skinned submeshes reach the GPU: the bone palettes every view reads, what each caller passes, and skinned
batching. The buffer's own rules (the frame's rows, the kept rows and when palettes move between them) are in the
class comment of `engine/engine/rendering/skinning_palette_buffer.h`.

- Skinned batching (`graphics.skinned_mesh_batching`) instances skinned submeshes by (mesh, material, LOD,
  submesh) in the G-buffer, velocity and shadow passes. Every skinned draw, batched or not (editor picking,
  outline and wireframe too), reads its bones from `skinning_palette_buffer`: one upload a frame, read by every
  view, `skinning_palette.sh` at `SKINNING_PALETTE_STAGE`. An instance carries its first row; a single draw gets it
  from `u_skin_rows` (`skinning_palette_buffer::bind(first, previous)`, rows acquired by
  `model_submit_extras::owner`).
- The G-buffer and velocity skinned shaders call the same `skin_palette_matrix` (EQUAL depth test).
  `u_world` / `u_prev_world` hold one matrix.
- `acquire` reserves rows keyed by the owner entity and `pack_pending` fills them at the end of each pipeline run
  (`deferred::finish_run_batches`): the palettes stay unchanged until then. A draw outside a run uses
  `acquire_packed`.
- Every caller passes the model's `get_skinning_pose_stamp()`, the previous palettes' stamp and
  `get_skinning_changes()`. Palettes that keep their stamp for `SKINNING_PALETTE_HELD_FRAMES` frames move to kept
  rows, uploaded once. A new write to `skinning_pose_` goes through `touch_skinning_pose()` /
  `clear_skinning_pose()`, or a model at rest keeps drawing its old palettes.
- A pose override whose bones partly moved (a broken destructible) rebuilds only those bones' skinning matrices and
  records them (`skinning_palette_changes`, from the stamp before to the new one); kept rows then take only those
  bones. A change from a stamp the buffer did not see packs the palettes whole, so a view that skipped a frame stays
  right.
- A skinned model is a mover only while its palettes differ from the previous frame's (`has_motion`); the batched
  skinned velocity draw takes instances whose previous rows differ from their current ones, and every instance of
  a material whose World Position Offset animates.
- One palette per submesh, at most `gfx::get_max_blend_transforms()` bones; `mesh::apply_skin_to_load_data` splits
  a submesh reaching more bones into pieces whose palettes fit.
- The skinned shaders take the blended bone matrix as affine (no divide by w), so `apply_skin_to_load_data` keeps
  each vertex's four strongest weights scaled to sum to one; a sum off one scales positions about the world
  origin.
- Skinned batching programs exist only while batching is on
  (`batch_collector::is_skinned_mesh_batching_enabled()`), and shadow programs while a run asks for them
  (`Programs::request` in `shadow.h`).

Suite: "skinning palettes" (the CPU side), "render culling / batching".
