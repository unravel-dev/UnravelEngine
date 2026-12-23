# Camera depth and the view origin

The two conventions every pass that reads depth or places geometry follows. Helpers: `engine/core/graphics/graphics.h`,
`shaderlib.sh`, `view_origin.sh`.

## Clip space

- Every backend renders with clip depth 0..1 and render targets whose first row is the top. OpenGL and WebGL 2 get both
  from bgfx's `BGFX_CONFIG_GL_NORMALIZE_NDC_CONVENTIONS` (`deps/3rdparty/bgfx/CMakeLists.txt`), and the renderer refuses
  to start on a backend that reports others. A depth buffer holds clip depth, readbacks arrive top row first, and no
  engine code or shader branches on OpenGL for either.
- Desktop OpenGL with ARB_clip_control clips depth 0..1 natively; OpenGL ES, WebGL 2 and older drivers map clip z
  through -1..1 in every vertex shader.
- bgfx keys GL program binaries by the shaders before it rewrites them: a change to that rewrite renames the GL cache
  folder (`renderer.cpp`).

## Reversed depth

- Camera views store the near plane at 1 and the far plane at 0, clear depth to 0 (`gfx::camera_far_depth`) and test
  nearer-is-greater. C++ uses `gfx::depth_test_nearer` and its siblings, shaders `isFarDepth`, `isDepthNearer`,
  `nearerDepth` / `fartherDepth` and `DEPTH_NEAR` / `DEPTH_FAR`: never raw LESS / GREATER, 0.0 / 1.0 or min / max on
  camera depth (suite "depth convention" counts the raw ones).
- Shadow maps and GI card captures keep standard depth with their own projections and tests.
- A sky test is exact (`isFarDepth`).
- A tolerance on device depth covers a view distance that grows as the near clip shrinks (the Scene camera's is 1 cm):
  compare view distances, or scale the tolerance with the depth.
- A float depth's step is relative to the depth, except on WebGL 2 and OpenGL without clip control, where clip z passes
  through -1..1 first: an error margin in device depth takes the larger of both (`ContactShadow`).
- There, a rasterized plane's depth also differs from the same plane's analytic depth by a share that grows as the near
  clip shrinks. A test of analytic depth against the scene's (the editor grid, `fs_grid.eshader`) loses at a 1 cm near
  clip; a margin wide enough for it lets the grid through surfaces a few centimetres above the ground, so the grid keeps
  a tight one and relies on clip control.
- An overlay that must win over coplanar geometry (the editor grid) biases by a few ulps plus a fraction of a pixel of
  depth slope (`max(abs(dFdx(d)), abs(dFdy(d)))`), not by a constant in device depth; check D3D and GL.

## The view origin

Camera passes draw around the camera, so the GPU never meets a large absolute position with a matrix.

- `camera::set_pass_view_proj` sets the rotation-only view and the camera position as the view origin
  (`gfx::set_view_origin`, per-view uniform `u_view_origin`); every `render_pass` starts at 0.
- Vertex mains place a vertex with `mulWorldOffset`: rotation and scale first, then translation minus the origin.
- Positions a pass uploads (lights, probes, boxes) are offsets from the origin.
- World-to-something matrices fold the move in double (`shadowmap_generator::submit_uniforms(stage, compare,
  view_origin)`, `get_world_to_map`, `camera::get_prev_view_projection_from_current_unjittered`).
- Code that needs the absolute position (graph nodes, world-locked caches, the editor grid's lines) adds the origin back
  (`viewOffsetToWorld`).
- A pass left at origin 0 keeps absolute positions and still works: GI, fog and post materials.

Verify: move the whole scene and the camera 10 km out and compare captures with the unmoved ones, with TAA jitter off so
debug views compare too.
