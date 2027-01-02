# Sun shadows

The sun's cascades (`engine/engine/rendering/cascade_placement.h`, `engine/engine/rendering/shadow.cpp`), dithered
casters and the terrains' sun shadow map (`engine/engine/terrain/terrain_sun_shadow.h`, `terrain_sun_shadow.sh`).
Shadow map caching: [change-tracking.md](change-tracking.md).

## Cascade placement

Sun shadow edges never move while the camera moves or turns (`shadow::place_cascades`; suite "cascade placement").

- A cascade keeps its texel size during play, and its crop moves only by whole pairs of texels of absolute light space
  (`cascade_snap_texels`). A crop sized per frame, fitted to what the view sees, makes every edge in it swim.
- `held_cascades` keeps each cascade as it was drawn (its crop, the view its casters are to reach, what it leaves out) for as long
  as it serves the camera, and places one that no longer does ahead of the camera. In a frame in which all serve, the one that will
  the least longer goes early, so seldom are two drawn in a frame. Each is judged alone against a fresh `place_cascades`: nothing a
  cascade is drawn for may depend on where another one is now.
- Each cascade is held for the way the light shone when it was placed (`held_cascade::light`), so the cascades of a light that turns
  have light spaces of their own: what reads a cascade's view, its direction or a box in its space takes that cascade's, never the
  light's as it stands. One is placed anew once the edge of a shadow would step by half a texel (`cascade_turn_texels`, for a caster a
  quarter of the Shadow Distance away), and each catches up with a light that stands still. A light too fast for that, or maps that
  are not kept, draw every cascade at every turn.
- What a crop may lie off its view (`cascade_slack_share`) draws a kept map less often and leaves receivers less of each crop: the
  cascades before the last lose reach, the last one grows and its texels with it, so its share is a quarter of theirs.
- The sizes come from the settings and the lens alone (Split 1 to 3, in metres, end the inner cascades' slices).
- The crops are placed around the camera's view, never from the scene: each inner crop covers the view from where the
  one before it stops, as far as its size reaches, and the last crop holds the whole view.
- Never place them over the bounding boxes of what the camera sees: a town built as one model, or a part whose box holds
  the camera, pulls the first cascade away from the nearest surfaces.
- They are placed around the culling camera. A shader takes a receiver's depth for the shadow distance from
  `u_csmDepthRow`, never from its own view matrix: another camera may draw the image.
- A raised camera's inner cascades cover air: a game seen from above pushes Split 1 out.
- The placement leaves the shaders' edge band to the next cascade (`cascade_edge_band`, the 0.01 / 0.99 tests in
  `fs_pbr_lighting.sh`, `mg_forward.sh` and `particle_lighting.sh`): widen one, widen both.
- The cascade a receiver reads (the smallest crop holding it inside the edge band) and the nested-cascade caster culling
  are one contract: change both. A cascade leaves out only a caster that lies whole in the part of the one before it that
  receivers read (`held_cascade::left_out`): that part is taken when the cascade is drawn, less a margin, and the cascade is drawn again
  once the nearer one no longer holds it. Models and plants alike ask `shadow_caster_view::takes`; the GPU cull of plants
  tests the same volumes, as the planes after those of the faces (`u_foliage_cull_planes`).

## A cascade drawn in part

Under a light that stands still a caster that moves has only its part of each cascade drawn anew (suite "shadow caching").

- `shadowmap_generator::note_held_casters` compares every caster with what the cascades hold of it (`held_casters`) and marks the
  tiles of the box it had and of the one it has, a texel wider. Anything a cascade draws of a caster (its parts, pose, level of
  detail, materials) has to be in `held_caster::content`: what is missing there stays in the map as it was.
- Quads clear the tiles in a view ahead of the map's; the casters that touch the tiles' extent are drawn again inside its scissor.
  One that also covers tiles that were not cleared writes the depth they hold again, so a part has to be drawn as the whole was:
  the same level of detail, and the small triangles of clusters by the same means (`shadow_map_fill`). A choice that depends on how
  much is drawn belongs to the whole map and is kept in `drawn_cascade`.
- The tiles are part of the one test of casters (`shadow_caster_view::part`), so models, submeshes and plants picked on the CPU are
  turned down beside them; clusters are on the graphics card (`cluster_raster::part`, `u_cluster_part`). Casters that move far
  apart have a wide extent and few tiles: what tests only the frustum, which goes around the extent, draws far more.
- A caster that is no model (a patch of terrain, plants, a trail) is known by its shadow key and its box, as nothing names it from
  frame to frame: a key has to tell all that its shadow shows.
- The pyramids that hide clusters cover the whole map, so a part builds them only where its share of the map's clusters pays for
  them (`tests_occlusion`).
- Only maps that hold the depth of clip space are drawn in part (`holds_clip_depth`); others are drawn whole.
- A material that moves vertices without a Max Offset casts outside its caster's box (`graph_material::has_unbounded_shadow`): the
  cascades that hold such a caster are drawn whole (`shadow_collection::unbounded_views`). Each source of casters answers for its materials.
- To check a change: move casters for a while, then compare with the same maps drawn whole at the same placement (turn Cluster
  Rendering off and on). They match within capture noise.

## Dithered casters

- A caster's pixel shader that dithers (coverage, a LOD fade) reads `viewIgn16x16` (`shaderlib.sh`), never its pixel:
  crops step over the world, so a pattern keyed on the pixel cuts the same leaves differently at every step and the
  shadow's edges boil while the camera turns.
- `viewIgn16x16` counts from the cascade's grid origin (`get_cascade_dither_origin`, set per view with
  `gfx::set_view_dither_origin`; every other view counts from 0). The even snap step keeps the GPU's 2x2 pixel
  quads, whose differences pick texture mips, on the same texels of the world.
- To check a change: hold the placement where it was (a temporary hook after `place_cascades` in `shadow.cpp`), turn the
  camera a few degrees and compare a capture with a live one at the same camera. They match within capture noise.

## The terrains' sun shadow map

One map per scene, beside the cascades, for the scene's sun in the deferred light, the volumetric fog and the GI cards.

- The lights and the fog combine it with the cascades by `min`. Inside the shadow distance only ground past what the
  answering cascade holds toward the sun counts (`GetTerrainSunShadowCascadeReach`), past it ground at any distance. A
  change to the cascades' depth range, bias matrix or caster culling changes that reach.
- In the deferred light the nearer ground blends in across the last cascade, up to the shadow distance
  (`PBR_TERRAIN_NEAR_GROUND_START`): a receiver must reach the shadow distance shadowed as past it, or the Fade Distance
  fade shows as a line that moves with the camera.
- A probe capture's cascades hold no terrain, so its sun counts the map at any distance.
- The GI cards' sunlight multiplies in ground past the stretch of the shadow ray that the distance field covers (with
  Detail Sun Shadows the meshes' own fields, [gi.md](gi.md)). They find the sun by its record in the GPU light buffer,
  and a new map relights them.
- Forward materials and lit particles read the cascades alone: they have no sampler stage left, and the directional
  PCF-compare light programs use all 16.
- The map's size and the passes a frame builds of it are project settings (`graphics.terrain`: Sun Shadows, Sun Shadow
  Passes Per Frame) for every view of the scene. Off, `terrain_system` lets every map go at once and the terrain
  shadows of probe captures go with them.
- The height grid also takes the far canopy of the view that builds the map (the first each frame), every crown
  standing (`TERRAIN_SUN_SHADOW_CANOPY_EYE`), so distant forests shadow the ground beside them. The canopy map's key and
  square are part of the grid's key: the grid draws again when that map moves or its plants change.

Verify: suites "cascade placement", "shadow caching", "terrain"; a turning and a moving camera over a forest at a low sun.
