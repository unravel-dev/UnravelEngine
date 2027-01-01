# Occlusion culling

Plants and clusters hidden behind nearer surfaces are left out on the GPU (`pipeline_occlusion.cpp`, `occlusion_pyramid.h`,
`occlusion.sh`; `render_feature::foliage_occlusion`, `render_feature::cluster_occlusion`). Read this before changing the test,
the G-buffer's phases, or adding something else that is culled this way.

- `deferred::begin_occlusion_test` makes a G-buffer phase's views, `finish_occlusion_test` builds the pyramid and dispatches
  the second pass. A new user culls in between: `occlusion_test::input` is what its first pass tests against, and what it puts
  aside is tested again by a dispatch into `occlusion_test::cull`.
- The first pass draws what the last frame's pyramid does not hide. The second tests the rest against this frame's depth, so a
  thing hidden wrongly (the camera moved, a door opened) is there in the same frame. What the first pass puts aside and no second
  pass follows is not drawn: whoever sets one up dispatches both.
- The second pass's draws are submitted with the first's, into a later view with `BGFX_DISCARD_NONE`: replaying the submit
  path costs the main thread a whole pass again. A pass that draws the same geometry again (velocity, a debug view) draws both.
- With decals in view the G-buffer has two phases. The last one that draws plants or rigid models builds the pyramid that stays
  for the next frame (`keeps_pyramid`); a phase before it builds one of its own, for its second pass. A phase after it tests against
  the pyramid of its own frame, which needs no second pass (`has_run_pyramid_`). What only the second phase draws hides nothing
  from the second pass of the first.
- The pyramid holds the farthest depth, from half the G-buffer's size down, 3 texels along an odd dimension
  (`hiz_pass::get_farthest_desc`, `cs_hiz_downsample.eshader`). The screen traces march another one, of the nearest
  depth. The GI fog volume reads the farthest one for its hidden cells. A reader takes every texel
  its rectangle touches (`farthest_depth.sh`), at a mip where those are few.
- The test reads up to `OCCLUSION_TEXELS` texels each way and stops at the first that shows the thing. Fewer, coarser ones take in
  more of what lies around it, and it stays drawn.
- Plants are tested as spheres (`is_occluded`), clusters as boxes (`is_box_occluded`). What is tested must be larger than what it
  draws: bounds that touch the surface can be hidden by its own depth of the last frame.
- A view culled for another camera tests that camera's own pyramid and has no second pass: its depth is not that camera's.
  `culling_view::max_depth_age` says how old it may be; a frozen view keeps one (`pipeline::hold_culling_depth`).
- After a camera cut nothing is tested: the old depth would hide things at random, more than the second pass has room for.
- `--gfx-disable feature:cluster_occlusion` (or `foliage_occlusion`) turns it off: the pictures must be the same, where the
  clusters' error is not raised in either.
- Tiled GPUs go without it (`avoids_tiled_gpus`): the second pass's view splits the G-buffer pass, a store and reload of every
  target. Measure on a phone before turning it on there.
- Suites: "foliage" (the pyramid, the bounds of a sphere and of a box, modelled line by line), "cluster meshes", "render feature support".
