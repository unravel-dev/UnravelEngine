# Particles

Contracts of the particle simulation, its GPU mirror and its draws: `engine/engine/rendering/particles/`,
`engine_data/data/shaders/particles/`. What shades a particle: skill `unravel-materials`.

## Records and evaluation

- `particle_eval.h` mirrors `particle_common.sh` (suite "particle motion" compares the constants); change both.
- A GPU record's `motion_offset` holds the age in `motion_offset_age_mask`, the bounce count above it and the rest bit
  on top; `particle_load` splits them, and CPU records never carry a count. A new bit there changes both.
- A particle at rest (Stick, or a bounce slower than Rest Speed) carries `motion_offset_rest_bit`
  (`PARTICLE_MOTION_REST_BIT`): the other bits are the age it came to rest at and its start is where it rests. Both
  evaluators give it no velocity and no turbulence and stop its spin at that age. Its record's velocity is the
  surface's unit normal when the emitter has Align To Surface on, else what it was.
- A quad built from a surface normal (Align To Surface in `particle_vertex.sh`) winds as a billboard does: its
  right x up points away from the side it shows. The other order is culled as a back face.

## Forces

Orbit, Radial and Converge To Point warp the particle's own closed-form path (`apply_forces` in `particle_eval.cpp`,
`particle_apply_forces` in `particle_common.sh`); a particle keeps no state for them.

- They act in simulation space, after drag, gravity and the speed curve and before turbulence: Radial moves the
  particle along the direction its path segment started in from the axis (the way it leaves when it starts on the
  axis), Orbit turns the result about the axis, Converge blends it to the target. No step divides by the distance from
  the axis, so a path that crosses it stays smooth.
- A path segment begins where its record says: the orbit and radial integrals count from its start, and one that began
  after birth (a bounce) counts the converge curve from its value there. A bounce stores the velocity it left with
  minus what the forces add there (`get_force_start_velocity`, in `cs_particle_collide.eshader` too).
- `PARTICLE_FLAG_FORCES` is the one force bit the shaders read; which force is on they read from the static row.
- `resolve_converge_target` reads the target entity on one thread, before the emitters update in parallel.
- The bounds come from `widen_by_forces`. The forces' top speed, in world metres, is measured from the
  simulation-space box of the paths the CPU knows as of the last update (`force_reach_` in `bake_forces`; a local
  emitter's before they converge), never from a box that speed widens.
- Contacts found ahead of time are found again when the axis, its origin or the converge point changes
  (`follow_moved_forces`). While they keep changing, a particle touches the plane it was before at the last update and
  is behind now (`schedule_carried_contact`, with `pending_contact::depth` to put it back on the surface), and sweeps
  start over.

## Collisions with physics colliders

- `ps_soa` includes no physics: it collides through a cast function (`ps_soa::particle_sweep`) that
  `particle_system::resolve_collisions` builds from the scene's physics world.
- The sweeps run on one thread after the parallel emitter update, at most `graphics.particles.max_collision_casts` a
  frame, each over a stretch of the path cut into chords. A contact found late still happens at its own tick: the path
  stays exact and only shows late.
- The cast function leaves out the colliders its sphere touches where it starts (an emitter inside its owner's
  collider, a particle lying on a surface) and reports that there were some.
- A contact, or a death, past what a path was swept waits for that stretch (`holds_for_sweep`,
  `holds_death_for_sweep`; a death at most a second).
- A contact is the last tick still clear of its surface, so a bounce starts outside it.
- Kill ends a particle at its contact without cutting its life earlier: a life that changes mid-flight moves every
  curve that reads it.

## Culling and Max Draw Distance

- Emitters, particles and the Max Draw Distance fade are culled from `render_view_params::draw_distance_eye` (the culling
  camera), and sorted and turned to `eye` (the drawing camera). In `particle_vertex.sh` positions are offsets from the
  drawing camera: take the other eye through `worldToViewOffset`.

## Collisions with Scene Surfaces

- They are rewritten on the GPU alone (`cs_particle_collide.eshader`, one dispatch per camera view from
  `collide_particles_with_scene` in `pipeline.cpp`): the record pool then holds what no CPU copy does, so a pool that
  grows is copied on the GPU (`particle_gpu::copy_grown_pool`), never restaged.
- The CPU's records stay as the particles were born: everything the CPU evaluates (events, sub-emitters, particle
  lights, mesh particles, the live count) follows the path without the contacts.
- Such an emitter always culls and sorts on the GPU, and its bounds hold every way a bounce can send a particle
  (`motion_bounds_params::bounces_unseen`).
- The depth variant tests the plane of the pixel under the particle, then looks the plane up again at its point
  nearest the particle: a plane runs on past the edge of what it belongs to, and without the second tap particles stop
  in the air beside railings and pillars.
- A particle behind a surface by more than its size or two frames of sinking is behind something, not in it.

## GI light

- A lit emitter whose Ambient Light is Global Illumination draws `vs_particle.eshader#graph_lit_gi` (`PARTICLE_GI` in
  `particle_lighting.sh`): each particle takes the radiance cache's L1 SH around it
  (`gi/gi_radiance_cache_surface.sh`) in place of the sky's. Every other lit emitter, and every emitter of a view
  without the GI, draws `graph_lit`.
- The cache's two buffers sit on the stages a material's third and fourth texture and the copy of the lit scene would
  take (`get_material_graph_particle_gi_stages`), so a material that needs those keeps the sky's light
  (`fits_material_graph_particle_gi`). The variant has no texture twin: the cache's buffers are no textures.
- The pipeline marks the cache for each such emitter through the box of its particle centres (`ps_soa::get_lit_aabb`),
  after the see-through models' points and the nearest emitter first (`deferred::collect_particle_gi_points`), one
  point in every lattice cube the box reaches. Emitters share the probes they mark, up to `max_particle_gi_probes`;
  the ones that fit are named to the particle pass (`pipeline::set_particle_gi_emitters`).

## Draws

- Particle sprites, trails and ribbons are shaded by materials alone: the particle pass owns the quads, the sort and the
  particle data on stages 0-4 and 7, and a material's graph the rest. The overdraw view is the one fixed particle
  program (`fs_particle_overdraw.eshader`).

Verify: suites "particle motion" and "particle emitter desc".
