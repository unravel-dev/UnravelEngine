# Sun shadows

The sun's cascades (`engine/engine/rendering/cascade_placement.h`, `engine/engine/rendering/shadow.cpp`), dithered
casters and the terrains' sun shadow map (`engine/engine/terrain/terrain_sun_shadow.h`, `terrain_sun_shadow.sh`).
Shadow map caching: [change-tracking.md](change-tracking.md).

## Cascade placement

Sun shadow edges never move while the camera moves or turns (`shadow::place_cascades`; suite "cascade placement").

- A cascade keeps its texel size during play, and its crop moves only in steps of `get_cascade_snap_texels` whole texels of
  absolute light space. A crop sized per frame, fitted to what the view sees, makes every edge in it swim.
- A longer step draws a kept map less often and leaves receivers less of each crop: the cascades before the last lose reach,
  the last one grows and its texels with it, so its step is a quarter of theirs (`last_cascade_snap_share`).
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
  are one contract: change both. A caster is left out of the farther cascades only when it lies inside a nearer crop less
  that band and the slack of its steps (`get_cascade_nesting`, `compute_shadow_view_mask`). The foliage culls take the same frustums,
  the GPU cull as the planes after those of the faces (`u_foliage_cull_planes`).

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
