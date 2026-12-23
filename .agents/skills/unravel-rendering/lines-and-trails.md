# Lines and Trails

The Line and Trail components' geometry, draws and shadows: `engine/engine/rendering/dynamic_geometry/`,
`engine/engine/rendering/pipeline/deferred/pipeline_dynamic_geometry.cpp`.

## Draws

- They have no mesh and no model: a camera run builds their triangles on the CPU in the mesh vertex layout, placed
  relative to the camera, and draws them from the frame's transient buffers (`deferred::collect_dynamic_geometry`).
- The ones whose Opaque or Dithered materials bind the same draw (`get_draw_hash`, `binds_same_draw`) are one G-buffer
  draw, in the phase after the decals (they take none). Each one with a see-through material is an entry of the
  translucency list, sorted whatever its Order Independent setting.
- A probe capture draws none. They draw no velocity, are no GI cards and mark no radiance-cache cells.
- Their one world matrix is a translation: a graph's object data reads no object.
- A Line that does not face the camera keeps its geometry between builds (`line_component::kept_geometry_`, keyed by a
  hash of what it follows but where the entity is). One that faces the camera is built per run, unless it casts a
  shadow: the frame then builds it for its shadow maps and copies it for the view (`keeps_geometry`).

## In other draw paths

- A draw path that walks models and should show them too (a debug view, an id or mask pass) calls
  `draw_dynamic_renderers` with a callback that calls `bind_dynamic_geometry` (`dynamic_geometry_draw.h`), as the
  editor's picking and gizmos do, with a state that culls nothing: a strip is a sheet.

## Shadows

- They are a caster kind of their own (`shadow_geometry_source`), built once a camera frame by
  `gather_dynamic_shadow_casters` for the ones a shadow-casting light can take a shadow from, and drawn from both sides.
- One caster holds one draw hash within one 32 m cell of the world. Its key is a hash of its vertices, placed relative to
  the corner of the 64 m cell the camera stands in, so a caster that holds still keeps its maps while the camera moves
  within the cell.
- A caster that cannot be drawn yet (its mask's shader is not compiled, the frame's transient memory is full) leaves its
  views' cached maps invalid, so they render again.

## Transient buffers

- A transient vertex or index buffer lives for one `gfx::frame`. No frame is submitted while a run records
  (`gfx::render_pass::run_scope`), but one can be between runs (`render_pass` flushes when views run out): a copy kept
  across runs records `gfx::get_render_frame()` and is made again when the number moved
  (`deferred::dynamic_shadow_caster::bind_shadow_geometry`).
