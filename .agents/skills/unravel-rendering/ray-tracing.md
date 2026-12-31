# Ray tracing API reference

The shared way to trace rays: through the world (distance fields or triangles), through the depth buffer, and the lists
that hand rays from one compute pass to the next. GI, SSR, SSIL, contact shadows and the editor's path tracer use it.
Shaders: `engine_data/data/shaders/tracing/`; C++: `engine/engine/rendering/tracing/`. What GI does with the rays:
[gi.md](gi.md).

## Gotchas

World rays (`tracing/rt_world.sh`; its header lists the functions and the representations):

- A ray through the world goes through `rt_trace_world` or `rt_world_occluded`, never through a march of its own. The
  includer names the representation with `RT_WORLD_BACKEND`.
- The options say what the ray means (it starts on a surface of this normal, `rt_world_leave_surface`; it ends on one,
  `ends_on_surface`), never a representation's own offset: each representation derives that itself.
- `rt_hit.t` is where the march stopped, short of the surface: a read of the surface cache takes `rt_hit_position`.
  `rt_hit.cell_size` is the voxel that answered.
- A trace whose hit is shaded in a later pass asks for no normal (`RT_FLAG_NO_NORMAL`) and calls `rt_world_normal`
  there. A representation computes the normal after its march loop, never inside it.
- A shadow or visibility ray calls `rt_world_occluded`, which stops at the first hit.
- A ray that goes on through a surface continues with `rt_trace_world_past`, which gives every surface once and in the
  same order on every graphics API. Only an exact representation (`RT_WORLD_EXACT`, the triangles) has it.
- Check a change to a march that should change no image on the compiled binaries (the DXBC of every includer stays the
  same bytes) or on the views that repeat exactly: card coverage, object grid, geometry normals, GI Scene Direct.

Screen rays (`tracing/rt_screen.sh`):

- A ray through the depth buffer goes through this file. `rt_trace_screen` walks the Hi-Z; `rt_next_screen_sample` takes
  equal steps and leaves the verdict on each sample to the caller (contact shadows, the reflections' distant trace).
- `rt_trace_screen` ends a ray just short of the screen's edges and of the far plane, so the sky is never a hit and no
  texel needs a clamp.
- Without a hit the ray is free up to `rt_screen_hit.position` and nothing is known past it: the next stage takes over
  there, or at `last_free` when the caller rejects a hit.
- A hit stops up to one texel's change of depth behind its surface, metres on a ceiling seen from afar at a flat angle.
  A tolerance fixed in metres loses those hits, and a larger one takes rays that pass behind objects for hits: trace
  with `RT_SCREEN_ANY_THICKNESS` and judge with `rt_screen_hit_confidence`, which adds the surface's own
  `rt_screen_depth_step`, as SSR and SSIL do.
- The march loop is sensitive: a texture size query, a clamp or one more value carried around it slows SSR and SSIL
  measurably. Time those two after a change to it.
- A trace reads a Hi-Z level at uv x its size, level 0's halved and rounded down, as the texture's;
  `cs_hiz_downsample.eshader` takes 3 texels along an odd dimension to stay conservative. A trace that skips walls near
  the lower or right edge points at this mapping first.

Ray lists (`tracing/rt_ray_list.sh`, `ray_list`):

- An entry is the texel that owns the ray and what the next pass cannot rebuild from it.
- `rt_append_list_slot` holds barriers: every thread of the group reaches it, so no pass returns before it.
- The probe gather and the reflections share one list (`gi_run_params::trace_rays`): the reflections run once the gather
  has spent its rays.
- A representation packs its own hit for a list (`rt_pack_world_hit`), and `rt_surface_cache_radiance`
  (`tracing/rt_hit_radiance.sh`) lights it. The cards take their tolerance from the hit's `cell_size`; an exact hit has
  none and takes `RT_EXACT_HIT_TOLERANCE`.

Triangles (`world_triangles`, the scene for `RT_BACKEND_TRIANGLES`, which the path tracer traces):

- The packing (`traced_geometry.h`, `tree_rows.h`, `world_triangle_rows.h`) and the rows of
  `tracing/rt_world_triangles.sh` change together. A change to it, or to the tree builder
  (`engine/core/raytracing/detail/`), raises `traced_mesh_file_version`.
- A node's bounds are bytes on a grid, rounded outwards (`packed_node`). The shader widens them for its own rounding
  (`RT_GRID_SLACK`, `RT_BOX_EXIT_WIDENING`): the "world triangles" suite sends grazing rays through a copy of that
  arithmetic, so change `rt_enter_boxes` and `enters_as_shader` together.
- A mesh's file beside its compiled file (`get_traced_mesh_file`) is open only while a LOD is read: Windows moves no
  folder that holds an open file. No deploy ships it.
- `triangle_residency` touches neither the device nor files, so its suite runs it on plain memory: device work goes to
  `triangle_pool`, the scene and the choice of LODs (`choose_triangle_detail`) to `world_triangles`.
- All that is wanted at a time must fit the pool: a choice counts a submesh's coarsest LOD and its finer one
  (`get_resident_bytes`).
- A finer LOD stays until its replacement is there, unless all gaps together are too small: then unwanted finer LODs go
  first (`triangle_residency::close_gaps`).
- A LOD's rows hold no address, only its instances' rows do, so the GPU can move it (`triangle_pool::move`). Uploads
  land at the start of the frame and moves in the view after: nothing is uploaded in the same frame to what a move
  leaves.
- Trees and vertices are two buffers, so each has the device's largest size to itself
  (`device_caps::max_storage_buffer_size`).
- Shaders read whole rows through a typed uvec4 view (`gpu_resource::make_uint4_buffer`, `make_dynamic_uint4_buffer`):
  raw `Load4` is slower on D3D12, which promises it no row alignment.
- A LOD's error is how far the full detail's vertices lie from its surface, measured when it is built. The importer's
  errors do not serve: each is the largest of all submeshes, and a mesh that bends has none.
- `get_detail_loss` says what the traced submeshes lack, also while finer LODs are still read: check it before judging
  a traced image.

Mesh field tables (`mesh_sdf_tables`):

- A reader of the meshes' fields (`gi/sdf_common.sh`) binds two stages, the brick atlas at 0 and the tables at 1,
  through `surface_cache_system::bind_sdf_instances`; the global field binds through `gi_pass::global_sdf_uniforms`.
- The tables hold no copy of their contents: the owners (`surface_cache_system`, `sdf_atlas`) keep them and say what
  changed.

## Verify

- Suites: "world triangles", "eshader files", "gi constants" (compiles every GI shader), "render feature shaders".
- A screen march change: SSR, SSIL, contact shadows and the GI in one scene, and the GPU times of SSR and SSIL.
- A triangles change: the path tracer view (`viewport_set_path_tracer`).

## Entry points

| Purpose | Path |
|---------|------|
| Rays, world, screen, light of a hit | `engine_data/data/shaders/tracing/rt_ray.sh`, `engine_data/data/shaders/tracing/rt_world.sh`, `engine_data/data/shaders/tracing/rt_screen.sh`, `engine_data/data/shaders/tracing/rt_hit_radiance.sh` |
| Ray lists | `engine/engine/rendering/tracing/ray_list.h`, `engine_data/data/shaders/tracing/rt_ray_list.sh` |
| Triangles of the scene | `engine/engine/rendering/tracing/world_triangles.h`, `engine/engine/rendering/tracing/world_triangle_rows.h`, `engine_data/data/shaders/tracing/rt_world_triangles.sh` |
| Triangle pool, residency, choice of LODs | `engine/engine/rendering/tracing/triangle_pool.h`, `engine/engine/rendering/tracing/triangle_residency.h`, `engine/engine/rendering/tracing/triangle_detail.h` |
| Mesh field tables | `engine/engine/rendering/gi/mesh_sdf_tables.h`, `engine/engine/rendering/gi/sdf_atlas.h` |
| Path tracer | `editor/editor/rendering/path_tracer/path_tracer.h` |
