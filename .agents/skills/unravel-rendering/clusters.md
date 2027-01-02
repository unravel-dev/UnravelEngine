# Clusters

Static submeshes are drawn from clusters of up to `cluster_max_triangles` triangles, picked on the GPU by what their
error shows (`engine/engine/rendering/clusters/`, `cluster_pass`, `cluster_draw_writer`, `shadow_cluster_draws`;
`graphics.cluster_rendering`, off by default). Read this before changing the builder, the file, the culls, the triangle test or
the buffers.

## What draws from them

- The G-buffer and the velocity pass of a camera run, and the shadow maps of every run. What `draws_from_clusters` refuses, and
  the mask pass, the G-buffer of probe captures and thumbnails, draw LODs. Both paths keep their error under a third of a pixel
  of a view 1080 high (`lod_screen_sizes.h`); a project may allow clusters more, up to a pixel
  (`graphics.cluster_pixel_error`), always or only while frames run late (`graphics.cluster_frame_budget_ms`,
  `cluster_frame_budget`; the time is that of the whole frame on the graphics card, which the editor's windows share).
- Every rigid submesh does, however few triangles it has, unless its material cannot, its model morphs or has a level of detail
  override, bias or screen sizes of its own, or its levels are meshes of their own. The walk that writes the model records answers
  that once a frame for each material of a model (`model_draw_material::takes_clusters`), so no view opens a component for it.
  A mesh without a compiled file, as the pieces of a destructible, has no clusters either: a game would build them in play.
- One indirect draw holds everything of a view that shares mesh, material and winding: any submeshes, in any places
  (`cluster_draw_list::begin_draw`). Nothing comes in as an attribute. An index names a cluster among those drawn and a corner
  of it, and the vertex shader finds the rest in the buffers (`cluster_vertex.sh`, the `clustered` variants): the instance, its
  matrix and material values, and the vertex in the mesh's own buffer. What a variant without clusters takes from an attribute
  or from instance data, the clustered one has to read there.
- Instances that move go into draws of their own (`cluster_pass`): the velocity pass draws only those, and only they carry their
  last matrix.
- Those buffers take the stages from `cluster_vertex_first_stage` on. A material that needs them for its textures keeps its LODs,
  as one that blends into the terrain does, and one that moves its vertices: its clusters' bounds and their stored positions hold
  the mesh as it is (`can_draw_clusters`). A graph with a vertex shader of its own has the clustered variants unless it has a
  World Position Offset.
- A shadow map picks its clusters by its own texels (`SHADOW_CLUSTER_ALLOWED_TEXELS`), never by the camera: a map kept by the
  caching would otherwise hold what another camera position asked for. A whole texel of error thins out the shadows of leaves
  near the camera, so only the last of several cascades allows one (`SHADOW_CLUSTER_ALLOWED_FAR_TEXELS`).

## Choosing clusters

- A cluster is drawn where its own group's error does not show and its coarser group's does: every cluster of a group has to
  come to the same answer, so both tests are one expression over the same `cluster_group_record`, in `cluster_view` and in
  `clusters.sh` alike. Any other test applies to a cluster's own bounds only after that choice, never to one of the two tests:
  the [occlusion](occlusion-culling.md), the frustum, and `cluster_facing` for clusters whose triangles the material's culling
  would all drop, which is made in the mesh's space, where a mirrored or skewed draw needs nothing for it.
- A cluster's error covers what its triangles move, not what they cover: loose pieces, as leaves, would vanish one by one within
  it. `raise_thinned_errors` (`cluster_mesh.cpp`) raises the error of a group that lost too much of its area at full detail.

- A cluster, a chunk and a range are bounded by a `cluster_box` along the mesh's axes, which decides what is out of view, hidden or
  facing away; a group by a `cluster_sphere`, where its error is measured. A box has a step of room at least on every side: one
  that ended where a wall's triangles do could be taken for hidden behind them, for good in a view without a second pass.
- Three tests narrow them down: the CPU lists the ranges a view may draw something of (`cluster_draw_list`), which is all it
  uploads beside the draws; `cluster_chunks.sh` lists the chunks of those, and `cluster_cull.sh` tests the clusters of these. The
  first two are made with what the clusters have in common (`cluster_extent`) and only ever keep too much. A chunk hidden as a
  whole is put aside with its clusters untested: the second pass makes the choice for all that were put aside.
- A small mesh has one range of one chunk. The CPU lists it untested and apart (`get_lone_ranges`): every view that sees the mesh
  draws of it, and a thread group tests 64 such ranges, where it tests one of the others.
- `cluster_draw_list` cannot know what a view draws of a range, only the most it can: what it appends for larger errors is there
  for views that may find no room, most of which do.

- A cascade of the sun that listed many clusters the last time (`get_least_tested_clusters`) leaves out the hidden ones as
  a camera does: against what its map held, then against what this draw put there. The two pyramids are one borrowed image, so
  no map keeps one. Small maps cost more to test than to draw. A map with color shares its depth image and is not tested.

## Leaving out triangles

- `cs_cluster_triangles.eshader` keeps, of the clusters picked, the triangles that may cover the center of a pixel; most of a
  far mesh's cover none. `cluster_triangle_test` (`cluster_view.h`) mirrors it, and the suite compares it with exact coverage.
  Its slack is everything that may put a corner elsewhere than the rasterizer does: the rounded positions, the arithmetic of the
  shaders and the rasterizer's own grid (`gfx::device_caps::max_corner_move`). A looser part costs triangles; a missing one makes holes.
  One slack counts for all corners of a cluster, and one that reaches behind the eye keeps all its triangles.
- `cs_cluster_showing.eshader` lists the clusters that have triangles left, so the step that writes the index buffer starts no group
  for the others, a fifth to nearly half of them. It is a step of its own: listing them where the triangles are tested costs more
  than it saves.
- The test takes the projection the draws use, jitter included. A view that draws with another matrix than its
  `cluster_view::raster` loses triangles at random.
- A shadow map that holds nothing but the depth of clip space (`shadowmap_generator::holds_clip_depth`) and lists many triangles has
  the small ones drawn by the same shader (`cluster_fill.sh`), as the rasterizer spends as much on one as on a large one: into a word
  a texel, which a quad puts into the map (`cluster_draw_writer::submit_filled`), again after the second pass. They use the rounded
  positions and cover exactly what those cover: with the slack of the test, edges grow and surfaces shadow themselves. With few casters
  the words of the whole map cost more than they save (`pays_to_fill`). Casters whose own program may clip them stay with the
  rasterizer (`cluster_draw_traits::may_fill`).
- With `graphics.cluster_small_triangles` (off by default, a switch in the stats overlay) a camera's small triangles are drawn so too.
  Each pixel keeps the depth and which triangle it shows (`cluster_fill::surfaces`). `cs_cluster_tiles.eshader` lists the tiles that
  each draw shows in, and the material's `cluster_surface` variant shades them: a pixel reads its three corners and works out what a
  vertex shader hands on elsewhere (`cluster_surface.sh`). A new input of the G-buffer main has to be worked out there too.
  A depth target of its own holds which draw each pixel shows (`cluster_pass::draw_surface_owners`), and the tiles of a draw lie at
  its number (`ClusterDrawDepth`): an equal depth test keeps a material from the pixels of others before its shader runs, so that
  variant neither leaves out a pixel nor writes a depth. A phase that lists too few triangles fills none (`pays_to_fill`, the rule of
  the shadow maps).
  Differences to the pixel beside cross from one triangle to another, so that variant reads textures with gradients held to those
  of its own triangle (`mg_gradient_scale`). The first pass puts the depths into the G-buffer, for the pyramid, and the surfaces
  draw once the whole phase is there. The second pass fills nothing: it brings back few clusters.
- Compute shaders cannot leave out a pixel, so a graph has that variant only where nothing but its Fade and its Camera Fade
  Distance can (`find_cluster_surface`), and a batch takes it while neither does on any of its instances. A Custom node whose code
  compares pixels on its own (`NEIGHBOUR_CODES`) leaves the graph without it: such code calls the `mg_` versions instead. What moves
  stays with the rasterizer, whose depth the velocity pass tests for.

## The file

- `build_cluster_mesh` writes a cluster as one run of words (`cluster_packing.h`, read by `cluster_words.sh`): its positions as
  steps from its least corner, its vertices in the mesh, its triangles, each value in as few bits as the cluster needs. The
  positions decide what to leave out alone; the draws read the mesh's vertices. A finer step keeps fewer triangles that
  miss every pixel, a coarser one takes less memory (`cluster_step_of_side`).
- The shaders read the word after each value with it, so a word follows the last cluster's.
- It is kept beside the compiled mesh (`get_cluster_mesh_file`): a change of the builder raises `cluster_file_version`. The
  editor writes the file when a view first asks for the clusters; a deploy of a profile with clusters on brings it in step
  (`editor/core/deploy/mesh_clusters.h`) and ships it. A game builds clusters only for a mesh made at run time: a model shipped
  without its file keeps its levels of detail, with a warning.

## Buffers

- The clusters of all meshes lie in one `cluster_pool`. A mesh goes into a gap by itself; without one the pool is made anew for all
  that are opened (`cluster_store::place_meshes`), exactly as large as they need the first time and with some spare after that.
  What one array names of another is moved to where that lies (`move_cluster`, `move_chunk`): a new reference has to be moved there
  too.
- The draws read a mesh's vertices and none of its indices, so the store drops the index buffers that nothing read for a while
  (`mesh::drop_idle_indices`), and a pass that draws a level of detail brings its one back. A pass that reads the indices of
  every mesh now and then would undo it.
- What compute writes (`cluster_draw_buffers`) belongs to the `cluster_store` and every view writes it again, a shadow map too:
  nothing reads it after its draws, or a camera's after its run. `gpu_frame_counts` adds up the counters while someone asks.
- Their size is fixed by the pixels of the largest view and a part for any view (`cluster_draw_buffers::get_room`), since only
  triangles that show take room, and many small things far away show a few each. A view that goes over is drawn with errors many
  times larger, which takes the leaves off trees and opens walls, so change the sizes only with views of a whole city from above.
  When what a view picked has none, `cs_cluster_coarsen.eshader` estimates what each of `cluster_coarsening_steps`
  error allowances, from the view's own on, would show, and the clusters are picked and tested again with the least that fits: the view gets
  coarser and no mesh goes missing. The stats show how far the error was raised; triangles counted as lost are holes.
