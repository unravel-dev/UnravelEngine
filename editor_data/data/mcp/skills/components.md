---
name: components
title: Component workflow + semantics
description: The list -> add -> set -> get -> remove workflow, how properties are shaped (nested objects, lists, enums, entity and asset references), and per-component knowledge - lights, particle emitters (semantics + recipes), lines and trails, physics bodies and shapes, joints, ragdolls, destructibles, character controllers, animation clips, world-space text, reflection probes, local volumes and post effects.
order: 40
---
# Component workflow and semantics

## Workflow

1. scene_list_components - the components you can add, with how many
   properties each has; scene_list_components {"component":"Light"} - that
   component's properties: names, types, enum values, ranges, read-only.
2. scene_add_components_batch to add the component. A C# script is component
   "Script" with its type_name (see the scripting skill).
3. scene_set_component_properties_batch with a properties object.
4. scene_get_component_properties_batch to read back (names: [...] reads only
   those, also the ones the current mode hides).
5. scene_remove_components_batch to take a component off again.

Every component's properties come from the reflection the Inspector uses:
names, ranges, enum values and descriptions match what a person sees there, and
writes go through the component's own setters.

## How values are shaped

- Nested settings are objects: {"light":{"intensity":3}}. A partial object
  merges into the current value - name only what you change.
- Lists are arrays and take the array's length; a list of objects merges each
  element by index (a shorter array drops the rest).
- Enums are strings: the value name ("res_512") or its label ("512"); case,
  spaces and underscores do not matter.
- Asset references are keys (or uids), null clears them; entity references are
  entity ids.
- Out-of-range values, unknown names and renamed names (reported with the new
  name) reject the whole call; nothing changes.
- Read-only properties (statistics, velocities) may be written back as read;
  a value that moved since the read is left as it is and reported in a warning.
- Undo restores the whole component as it was, hidden settings included.

## Light

Light has enabled and a nested light object: color, use_temperature,
temperature, intensity, indirect_intensity, type (directional | point | spot),
casts_shadows, source_radius / source_length, max_draw_distance,
draw_distance_fade, point_data {range}, spot_data {range, inner_angle,
outer_angle}, shadow_params {type, strength, resolution, depth_bias_texels,
normal_bias_texels, slope_bias_texels, near_plane, far_plane, pcf / pcss / vsm /
esm settings}, directional_shadow_params {splits (the cascade count), split_1,
split_2, split_3 (metres where cascades 0 to 2 end), last_border (metres of
fade before far_plane), stabilize} and contact_shadow {enabled, ray_length,
occluder_thickness, max_distance, opacity}.
The three biases are in shadow-map texels. Example:
{"light":{"type":"spot","intensity":15,"spot_data":{"range":10,"outer_angle":45,"inner_angle":22}}}.

enabled false switches a light off without deactivating its entity: no direct
light, no shadows, nothing in the global illumination.

use_temperature gives the light the color of temperature (Kelvin: candle 1900,
warm bulb 2700, daylight 6500, blue sky above 10000), and color tints it; the
brightness stays. shadow_params.strength is how dark the shadows are: 0.7 leaves
30% of the light in them. max_draw_distance (metres from the camera to a point
or spot light, 0 = no limit) turns a light off past it, with its shadows and its
global illumination, fading over the last draw_distance_fade metres: give one to
the lamps of a large scene. Reflection probes keep the light at any distance.

Spots aim along their forward axis: rotation_euler [90,0,0] points straight
down. Point and spot intensity is luminous intensity with an inverse-square
falloff: a surface at distance d receives intensity / d^2 (a directional
light's intensity is that illuminance directly), and range only fades the light
to zero at its edge. To light a surface d metres away as brightly as a
directional light of intensity E does, use intensity E * d^2 - e.g. a museum
key light 3 m above a plinth under a dim sun of 1: intensity ~9-20, range ~10,
outer_angle 30-60, inner_angle roughly half of outer, casts_shadows true.
source_radius (sphere) and source_length (tube along the light's local Y axis)
size the emitter in metres: wider, softer highlights at the same total light.

## Particle Emitter

Every key below is a reflected property, named as the inspector's tooltips
describe it; enum values are snake_case (older spellings such as "OutExpo"
are accepted). A get without names leaves out the settings of other modes
(hidden in the inspector too); name them to read them anyway. A renamed key is
rejected with its new name.

Emission:
- lifetime [min,max] = particle life in seconds; duration = seconds of one
  emission cycle (loop:true repeats it, a one-shot stops once its last particle
  is gone); emission_rate = particles per second; rate_over_distance =
  particles per metre the emitter moves (trails and footprints stay evenly
  spaced at any speed and frame rate).
- bursts [{time,count:[min,max],cycles,interval,probability}] fire on top of
  the rates in every cycle: an explosion's flash at 0 s and its debris at
  0.05 s; cycles 0 repeats every interval until the cycle ends. emission_rate 0
  with bursts is a one-shot; with neither, scripts fire it with Emit(count).
- shape sphere | hemisphere | circle | box | rect | cone | line | torus | mesh,
  sized by shape_scale and offset by shape_position (circle + [1.3,0.1,1.3] is
  a flat disc). cone_angle (degrees) slants a cone's rim, torus_thickness is the
  tube's radius as a share of the ring's, shape_mesh (a mesh asset) with
  shape_mesh_mode surface | vertices spawns over a model.
  direction up | outward | inward (outward follows the normals of cone, torus
  and mesh); direction_spread (degrees) widens it.
- prewarm true starts a looping emitter full (one particle lifetime of emission
  already alive) when it first plays after it is created or reset: ambient fire,
  smoke and mist do not build up at scene start.
- auto_play false keeps an emitter stopped when the scene starts or it is
  instantiated, until Play(); use it for one-shot effects scripts trigger.

Motion (exact at any frame rate; there is no per-frame integration):
- start_speed [min,max] m/s; speed_over_life [{progress,value}] multiplies that
  launch velocity; drag (per second) decays it so gravity and acceleration
  reach a terminal speed; gravity_scale 1 falls (fountains); acceleration
  [x,y,z] m/s^2 is wind or buoyancy; inherit_velocity carries the emitter's own
  motion.
- motion_easing (linear, out_expo, out_cubic, ...) remaps a particle's time:
  out_expo bursts out and settles - explosions, novas. spawn_along_path 1
  spreads a moving emitter's spawns along its path (smooth trails).
- turbulence_strength (metres, 0 = off) swirls particles through a curl-noise
  field: smoke billows, embers wander, magic churns. turbulence_frequency
  (swirls per metre), turbulence_speed (swirls per second, 0 freezes the field),
  turbulence_over_life multiplies the strength over life.
- Forces bend the particles' own paths, exact at any frame rate like the rest
  of the motion. orbit_speed (degrees per second, 0 = off, the sign picks the
  way round) turns them about force_axis, a direction in the emitter's space
  through its origin (any length; [0,0,0] is up): vortices, tornadoes, swirls
  around a pickup. radial_speed (m/s, 0 = off) moves each particle straight
  away from that axis, the way it lay from it at birth, or toward it when
  negative, no further than the axis. orbit_over_life and radial_over_life
  [{progress,value}] multiply the two speeds over life. In world simulation
  space the axis stays with the emitter: move the emitter and the live
  particles turn about its new place, so a vortex that travels reads best in
  local simulation space.
- converge_to_point true brings the particles to a point over their life:
  converge_over_life [{progress,value}] is how far each has gone (0 = on its
  own path, 1 = at the point; it rises from 0 to 1 by default, and a curve
  that falls from 1 lets the particles out of the point instead).
  converge_target is the entity they go to (an entity id; null = the emitter
  itself) and converge_offset [x,y,z] the point in that entity's space. The
  target may move: pickups flying to the player, energy gathering before a
  blast. Once the target is destroyed the particles go on to where it was
  last. The Scene view draws the axis and the point for a selected emitter
  (Gizmos > Particle Emitter > Forces).
- Collisions follow the paths the forces bend. While what the forces hang on
  moves (the target, or a world emitter that orbits or pushes its particles),
  an emitter that collides with planes or physics_colliders looks for its
  contacts again every frame: keep such emitters to a few thousand particles,
  or collide with scene_surfaces.
- collision kill | bounce | stick with collision_planes [[nx,ny,nz,offset]]
  (world normal and offset from the emitter along it; [[0,1,0,0]] is the ground
  at the emitter's height); restitution, friction and max_bounces shape the
  bounce. World simulation space only. collision_radius_scale (default 1) makes
  a particle touch with its edge, half its size from the surface, so sprites
  and meshes rest on the floor; 0 = its centre.
- collide_with planes (default) | physics_colliders: the planes and the
  colliders of the physics world, by collision_layers (layer names, indices,
  "everything"). Colliders are touched in play mode only; in edit mode the
  particles collide with the planes alone. collision_quality low | medium |
  high trades casts for how soon a moving collider is noticed. Each particle
  costs a cast every half second of its path at medium, more on a curved path;
  graphics.particles.max_collision_casts (2048, 512 on new Android and Web
  profiles) limits a frame, and stats_get's particle_collision shows the casts
  and the particles left waiting, whose contacts come late. Use it for
  hundreds to a few thousand particles: sparks, debris, shells, splashes.
- collide_with scene_surfaces: the particles touch whatever a camera draws,
  found on the GPU for each view that shows them, in edit mode and in play,
  with no physics and no planes. It costs the CPU nothing, so it suits tens of
  thousands of particles: rain, snow, embers, sparks. A contact happens where
  the particle is in a frame, not at the exact place its path crossed the
  surface. The game is told of no such contact: it sends no collision event,
  leaves no collision_decal and fires no sub-emitter, and deaths (death
  events, sub-emitters on death), particle lights and the particle count
  follow the path the particle would take without it, so a splash where rain
  lands needs planes or physics_colliders. The particles of an emitter no
  camera draws touch nothing, only opaque surfaces count, and mesh particles
  do not collide this way. max_bounces counts to 63. The project's
  graphics.particles.scene_collision picks what is tested: depth_buffer
  (default: what the camera sees, so nothing behind a surface or off screen),
  distance_field (the GI's distance field where the view has one: surfaces
  off screen too, rounded to its voxels) or off. A view's stats_get
  particles.scene_collision_tested counts the particle slots it tested.
- stick leaves a particle where it touched for the rest of its life (snow,
  splats). rest_speed (m/s, 0 = off) does the same to a bounce slower than it:
  debris that settles needs max_bounces around 16 and rest_speed around 0.5.
  align_to_surface lays a resting quad flat on its surface and stands a mesh
  upright on it (set soft_fade_distance 0 with it). lifetime_loss (0..1) takes
  that share of the remaining life at each contact; bounce_scatter (degrees)
  turns each bounce at random within a cone, for rough ground.
- collision_decal {enabled, material, size:[min,max], lifetime, fade_out,
  probability, attach_to_entity} leaves a decal at each contact in play mode
  (scorch marks, splats): a Decal material, or the engine's default when
  empty. At most 32 a frame for one emitter; they share the 256 transient
  decals of Decals.Spawn.
- Script events are off until asked for: send_birth_events,
  send_death_events, send_collision_events deliver OnParticleEvents(batch)
  once a frame to the scripts on the emitter's entity (or its nearest parent
  with scripts); notify_hit_entities delivers OnParticleHits(batch) to the
  scripts of the entity whose collider was touched (damage). Each event has
  type, position, velocity, normal, surfacePoint, color, size and entity.
- sub_emitters [{trigger:birth|death|collision,target:<entity id>,count,
  probability,inherit_velocity,inherit_color,inherit_size}] burst another
  entity's emitter at each event: sparks where embers land, smoke where a
  rocket dies. Give the target emission_rate 0 and auto_play false. A target
  of null is a slot not assigned yet.

Look:
- size_over_life [{progress,min,max}] is the size over the particle's life and
  every key counts: [0 at 0, full at 0.07, full at 1] pops in, [0, full at 0.5,
  0] grows then shrinks. Each particle picks its place in the min..max range at
  birth and at death and drifts between the two. size_axes [x,y,z] multiplies
  it per axis, and size_axes_over_life [{progress,value:[x,y,z]}] squashes and
  stretches it over life (raindrops, shockwaves, flattening smoke); z is the
  depth of mesh particles.
- color_gradient [{progress,color:[r,g,b,a]}] uses every key. Fade alpha in
  from 0 at progress 0 and out to 0 at 1 to avoid popping.
  random_between_gradients true mixes it with color_gradient_b by a random
  amount per particle (sparks from yellow to red). intensity_over_life
  multiplies color_intensity over life (embers that flare and cool).
- render_material is what the particles draw: a Surface material whose output
  has Particle Use on. The engine's own are in
  engine:/data/materials/particles/: particle.mat (alpha blended, what a new
  emitter has), particle_additive.mat (fire, sparks, magic),
  particle_premultiplied.mat (a texture whose colour carries its alpha) and
  particle_modulate.mat (darkens what is behind by the colour); a "_mask" in
  the name (particle_mask.mat, particle_mask_additive.mat,
  particle_mask_modulate.mat) reads the texture's brightness as the opacity,
  and "_normal_map" at the end reads a normal map for surface lighting. A
  material of your own: material_graph_set with particle_use "on" (the
  material-graphs guide).
- material_overrides holds the emitter's own values of that material:
  {"textures":{"Texture":"app:/data/Textures/smoke.png"}} gives it its
  texture, {"parameters":{"Tint":[1,0.5,0.2,1]}} a parameter of a material
  that has one; a name with null reverts it, "revert_all":true drops them
  all first. Emitters whose overrides hold the same values still draw in one
  batch. Set render_material before material_overrides (in one call the
  keys apply in the order given).
- custom_data_x / custom_data_y [{progress,value}] are two values over each
  particle's life that a material reads through its Particle Custom Data node
  (a dissolve amount, a glow).
- color_intensity above 1 (6-10) makes additive effects glow through bloom.
- A scene saved while emitters had texture, texture_mode, blend_mode and
  normal_texture of their own loads as the engine material of that look with
  the textures as overrides. Those four keys are not properties of the
  emitter: set render_material and material_overrides.
- Flipbook textures: texture_sheet_tiles [8,8] with texture_sheet_cycles 1
  plays an 8x8 sheet once per particle life. texture_sheet_use_frame_curve
  with texture_sheet_frame_curve (0 = first frame, 1 = last) holds, speeds up
  or reverses it; texture_sheet_random_row plays one random row per particle
  (several animations in one sheet). frame_blending true crossfades frames of
  a sheet that plays slower than about 30 frames per second.
  erosion_over_life (0..1) dissolves texels below that alpha.
- align_to_direction true turns particles so the texture's top points along
  their motion, within the quad's plane in every render mode (camera-facing
  sparks, arcs crawling flat over the floor, upright streaks). Draw
  directional art pointing up and stretch it with size_axes y (sparks
  [1,3,1]); a start_rotation of [90,90] turns art drawn sideways.
- render_mode billboard | horizontal_billboard | vertical_billboard |
  camera_facing | stretched | trail | ribbon | mesh | fixed_axis. trail draws
  each particle's own past path over trail_length seconds (it curves with
  gravity, drag and turbulence), narrowing to trail_width_end (share of the
  size) and fading toward its tail; a trail is drawn in more pieces the
  larger it is on screen, and in one where nothing bends its path (no
  gravity, acceleration or turbulence). ribbon joins the emitter's live particles,
  oldest to youngest, into one strip: a moving emitter with a high rate (or
  rate_over_distance) leaves a ribbon behind it; ribbon_texture_mode age (the
  texture flows with the particles' age) | stretch (once head to tail) | tile
  (repeated every ribbon_tile_time seconds of age). ribbon_facing camera (the
  width faces the camera) | launch_direction (the width runs along each
  particle's launch direction as it was at birth). ribbon_count (1-64) makes
  that many ribbons: each particle born joins the next one in turn, and each
  ribbon is a stream of its own, born at one place of the shape and launched
  one way at one speed of the start_speed range - a still emitter with a
  cone shape gives that many jets, a moving one with a circle or line shape
  that many strands side by side. Lowering it lets the ribbons that are
  left over fade out as they are.
  ribbon_smoothing none | low | medium | high bends the ribbon along a
  smooth curve between two particles (2, 4 or 8 pieces a stretch), so a low
  emission_rate still draws a round arc. A sword slash: a world-space
  ribbon emitter at the blade's middle, rate_over_distance, a slow launch along
  the blade (shape direction / start_speed ~0.01), size = blade length,
  launch_direction - it sweeps the blade's arc as one sheet. trail never makes
  a weapon trail: a particle that stays where it was born has no path to draw
  (and in local space the path moves with the emitter). fixed_axis stands each
  quad along facing_axis (emitter space, [0,1,0] = vertical billboard) turning
  about it toward the camera: beams, grass, streaks along a slope.
- stretched: stretch_camera_velocity_scale 1 stretches particles by their
  motion as the camera sees it (rain and snow streak when the camera moves
  through them); 0 = their own motion only.
- render_mode mesh draws render_mesh (a mesh asset key, e.g.
  "engine:/data/meshes/cube.emesh" or "engine:/data/meshes/sphere.emesh"; the
  earlier spelling "engine:/embedded/cube" loads the same mesh) per particle with
  render_material (unset, or one of the engine's particle materials = the
  mesh's own materials), drawn, lit, shadowed
  (mesh_cast_shadows) and with motion vectors like the scene's models: debris,
  rocks, shells, leaves. Size 1 is the mesh's own size, times size_axes (and
  size_axes_over_life, z included); start_rotation / spin_speed tumble each
  mesh about an axis of its own, align_to_direction points its +Y along the
  motion. The color
  gradient's alpha (and opacity) fades meshes out by dithering, as LOD
  transitions do (they stop casting shadows below half); its color does not
  apply to meshes.
- Horizontal billboards follow the entity's rotation: spin the entity to spin a
  ground rune; local simulation_space plus a spinning entity swirls particles.
- start_rotation [min,max] is each particle's start angle in degrees (0-360
  keeps smoke and fire from repeating one orientation); spin_speed [min,max]
  spins it in degrees per second, spin_over_life multiplies the spin over life
  (debris that settles), and random_spin_direction true spins half the other
  way. A [35,35] spin_speed turns a ground rune without turning its entity.
- size_by_speed_multiplier / color_by_speed_gradient scale and tint by speed
  over size_by_speed_speed_range / color_by_speed_speed_range ([min, max] m/s);
  lifetime_by_emitter_speed_curve scales the lifetime over
  lifetime_by_emitter_speed_range (the emitter's own speed, m/s).
- soft_fade_distance (metres, 0 = off) fades particles where they meet the scene
  behind them: smoke, mist and glows near the floor stop cutting hard lines.
- lighting says how a lit material's Base Color shows: unlit (default: it is
  emitted light - fire, magic, sparks) | volumetric (lit once per particle by
  the sky, the sun with its shadow and up to 4 nearby lights, the same from
  every side - smoke, dust, steam) | surface (lit like a small sphere;
  lighting_wrap 0..1 softens the terminator; a material that gives a Normal,
  as the engine's "_normal_map" ones do from their Normal Map texture, lights
  each pixel by it so smoke and debris show their shapes). receive_shadows
  false ignores the sun's shadow. A material whose Shading Model is Unlit, as
  the modulate ones, ignores lighting.
- ambient_light says where a lit emitter's particles take the light around
  them from: sky (default: the sky's light, the same wherever a particle is) |
  global_illumination (the scene's bounced light where each particle is, so
  smoke in a dark room is dark and takes the colour of what is lit beside
  it). The second needs a view whose Global Illumination runs and a material
  with at most two textures that reads no Scene Color. The emitters of a view
  lit that way share the probes for a box of particles about eight metres a
  side near the camera (a larger one farther away), the nearest first, and one
  that does not fit keeps the sky's light, as the particles do wherever one of
  these is missing.
  stats_get's particle_emitters.lit_by_gi counts the emitters a view lit that
  way.
- light_count > 0 turns the emitter's brightest particles into point lights
  without shadows (light_intensity candela at full brightness, light_range
  metres, light_color_from_particle): embers and sparks light the floor and
  walls around them. A view draws at most 64 particle lights.
- sort_priority (integer, default 0) sets the draw order against other emitters,
  whatever their blend mode: lower draws first, higher composites on top; equal
  priorities draw back to front by distance. Typical layers: ground decals,
  scorch marks and floor rings -10, ground mist -5, fire 0, smoke over it 1,
  sparks and debris 2, flashes 3. sort_mode orders an emitter's own particles
  (automatic, oldest_first for trails of smoke, ...); sort_backend gpu | cpu
  picks where they are culled and sorted.

Cost:
- primitive octagon draws round textures (soft dots, smoke puffs) with about
  17% fewer pixels; primitive cutout draws an 8-sided polygon around each sheet
  frame's texels above cutout_alpha_threshold, baked from the texture (the
  same image, often half the fill for sparks, flames and debris);
  half_resolution draws large soft effects (smoke, fog, dust)
  at a quarter of the fill cost; write_velocity gives fast debris and sparks
  motion vectors so anti-aliasing keeps them crisp (one more draw).
- max_draw_distance (metres, 0 = no limit) culls a distant emitter, fading over
  draw_distance_fade; max_screen_size caps a particle's size next to the camera.
- culling_mode renderer_based (default) freezes an emitter no camera sees;
  always_simulate keeps it running.
- Project-wide quality: settings_set {"graphics.particles":{"spawn_scale":0.5,
  "sorting":true,"force_half_resolution":false,"min_screen_size":0,
  "max_drawn_particles":0,"max_particles_scale":1,"max_lighting":"surface",
  "max_collision_casts":2048,"scene_collision":"depth_buffer"}}
  scales every rate and burst and every emitter's capacity, can skip the
  emitters smallest on screen, and caps the lighting (volumetric: surface
  lights as volumetric; unlit: lit particles draw unlit).

Preview and diagnose with particles_control_batch: emit a burst emitter's
count, play / stop a looping one (with_children for a whole effect), and read
num_particles and simulated per emitter.

Starting recipes: fire (circle, up, rate 70, life 1.0, additive, 8x8 flipbook,
intensity 8, scale shrinking 1.2 -> 0.35, light_count 1 for its glow); smoke
above it (rate 16, life 3, normal blend, lighting volumetric, half_resolution,
turbulence_strength 0.3, scale growing 1 -> 2.6, gray fading alpha); sparks
(sphere, up, start_speed 5-7, gravity_scale 1, collision bounce on
[[0,1,0,0]], small shrinking quads, additive, intensity 10); magic trail
(rate_over_distance 20 or render_mode ribbon on a moving entity).

## Physics

- body_type: static (immovable), kinematic (transform driven), dynamic
  (simulated). Dynamic bodies need is_using_gravity true and a mass.
- Physics added to an entity with a Model starts with a shape that fits it: a
  sphere, capsule or cylinder for those built-in shapes, the box of the bounds
  for every other mesh. Read shapes back and set your own where a box is too
  coarse. On an entity without a Model it starts with NO shapes, and a body
  without a shape collides with nothing - things fall straight through it.
  audit_run reports such bodies (rule physics.body_without_shape).
- A new body is static and has gravity off: set body_type and
  is_using_gravity for one that falls.
- shapes is an array: {type:"box",center,extends,rotation} | {type:"sphere",
  center,radius} | {type:"capsule"|"cylinder",center,radius,length,rotation} |
  {type:"mesh",center,mesh_asset,collision_type:"convex"|"concave"} (convex
  for dynamic bodies). rotation is Euler degrees in the body's space: a
  compound of turned boxes makes an L, a ramp or a chair; a capsule lies down
  with rotation [90,0,0] or [0,0,90]. Omitted fields take defaults: box extends [1,1,1] (FULL
  size - a unit cube), sphere radius 0.5 (a real radius - the 1 m sphere
  primitive), cylinder radius 0.5 and length 1. With is_autoscaled true (the
  default) they are multiplied by the entity scale, so a scaled cube primitive
  needs only [{"type":"box"}] and a sphere primitive [{"type":"sphere"}]. The
  cylinder primitive is 1 m across but 2 m tall (Y from -1 to 1), so a scaled
  cylinder primitive needs [{"type":"cylinder","length":2}]. A shape written with its own type
  keeps the fields you leave out.
- For meshes, set center/extends from the model AABB (assets_get_mesh_info's detail_bounds), or
  use a mesh shape. A convex mesh shape of a detailed mesh keeps its outermost
  points (at most 128 hull faces): close to the mesh,
  not exact, so a primitive is better where one fits. A mesh thinner than a
  thousandth of its length makes no convex shape (the log says so).
- freeze_position / freeze_rotation are [x,y,z] booleans for the world axes
  and hold dynamic bodies only; include_layers /
  exclude_layers take layer names, indices or "everything" / "nothing".
- Nothing simulates in edit mode; test with play mode (verification skill).
- Domino-style chains: spacing must be less than tilt reach - a 1.4m tall
  domino tilted 30 degrees reaches about 0.7m.
- Surfaces: a physics material sets bounce (restitution 0..1) and grip
  (friction, 0 is ice). assets_create_batch {"type":"physics_material"} makes
  one, assets_list_properties {"type":"physics_material"} shows the ranges;
  assign it with property material on the Physics component. Bodies read it
  when they are built, so it shows in play mode.
- Contact events (sensor_events, collision_events, sensor_exit_on_destroy) are
  ON by default - triggers and collisions already reach scripts. Turn one off
  only to save cost; collision_exit_on_destroy is the one that starts off.
- velocity / angular_velocity / is_sleeping are read-only: the simulation writes
  them, so read them in play mode to confirm something moves.
- Motion: gravity_scale (0 floats, 0.2 drifts down slowly), linear_damping /
  angular_damping (per second: speed falls by e^-damping each second; 2-5
  feels like water), is_continuous (fast small
  bodies against other moving bodies), can_sleep, surface_velocity (a conveyor:
  the surface moves along its contacts in the body's space while the body stays
  put, e.g. [0,0,2] on a static belt).
- Physics material rolling_resistance (0..1) stops rolling balls and capsules.
- A body whose entity scale changes rebuilds its shapes on the next step (scale
  is built into the shapes), which is costly for mesh
  colliders scaled every frame.
- interpolate (off by default) places a dynamic body between its last two
  physics steps every frame. Turn it on for bodies the camera follows (a car
  and its wheels) or that the player watches closely: physics steps at a fixed
  rate, so at another frame rate such a body stalls in some frames and jumps in
  others. Writing the transform still teleports the body at once.
- Script casts (Physics.Raycast, SphereCast, BoxCast, CapsuleCast and their
  *All forms) normalize the direction, so its length does not matter. An
  infinite or huge maxDistance (the default is Mathf.Infinity) runs as a long
  finite query. RaycastHit.point is the contact point on the surface hit, for
  shape casts too (not the shape's centre), and RaycastHit.distance is how far
  the ray or shape travelled before it touched. Every *All cast and overlap has
  a *NonAlloc form (RaycastNonAlloc, SphereCastNonAlloc, BoxCastNonAlloc,
  CapsuleCastNonAlloc, SphereOverlapNonAlloc, BoxOverlapNonAlloc,
  CapsuleOverlapNonAlloc) that fills a caller's array and returns the count:
  use those in per-frame code.

## Joint

A joint is its own entity, like Unreal's constraint actor: its transform (moved
by anchor, turned by axis_rotation) is the joint frame, read when play starts.
Its X axis is the hinge, slider, twist or wheel axis.

- body_a: the entity it hangs on (null = the world). body_b: the entity it holds
  (null = the joint's own entity). Every body the joint uses needs a Physics
  component: body_a when set, and body_b or, when it is null, the joint's own
  entity. body_a and body_b must be two different bodies; body B is normally
  dynamic. The Joint inspector says which of these is missing.
- type: fixed | hinge | slider | ball | distance | wheel.
- collide_connected (off by default): whether the two jointed bodies still
  collide with each other.
- limits {enabled, lower, upper, cone_angle}: hinge and ball twist in degrees,
  slider and wheel suspension in meters, distance min / max length (a rope:
  enabled with upper = the rope length). cone_angle is the ball's swing, the
  half angle of its cone in degrees, at most 90.
- Distance joints: distance is the length kept in meters (0 = the distance
  between the anchors when the joint is made); connected_anchor is the point
  held on body B, in body B's space.
- spring {enabled, frequency (Hz), damping_ratio, target, target_rotation}:
  pulls to a target (a self-closing door: hinge spring target 0); a fixed joint
  with a spring is soft; for a wheel it is the suspension.
- motor {enabled, speed (deg/s or m/s), max_force}: hinges, sliders, distance,
  wheel spin. friction resists motion while the motor is off (heavy doors).
- steering {enabled, angle, limit, max_torque}: wheels only. The wheel holds
  the angle; max_torque is what limits it.
- Vehicles: give each wheel body a sphere shape of the tire radius, and keep
  the cylinder as the visual. A cylinder shape is a many-sided prism that bumps
  over its faces, so it rolls slowly and loses grip. Keep the drive torque per
  wheel below friction x load x radius, or the tires spin and cannot steer.
- break_force / break_torque > 0 make it breakable; scripts get OnJointBreak.
- state (read-only, play): is_active, is_broken, angle, position, speed, force.
- Typical frames: a door hinge stands up -> axis_rotation [0,0,90] (X turned to
  +Y); a hinge about world Z -> [0,-90,0]; a slider pointing down -> [0,0,-90].
- Chains and bridges: one ball or hinge joint entity between each pair of
  links, placed where they touch, body_a = the link above, body_b = the next.

## Ragdoll

On the entity with the skinned Model. Add the component, then physics_ragdoll
{entity_id} builds the bodies from the humanoid skeleton (the inspector's Auto
Setup): capsules fitted to the skin, boxes on the soles of the feet. Bodies are
bound to bones by name; shapes are in bone space.

- bodies[i]: bone, shape, mass, joint (ball | hinge | fixed), joint_rotation,
  swing_limit (the ball's cone half angle in degrees, at most 90), swing_offset
  (Euler degrees: turns the centre of the swing cone on the parent's side, away
  from the bone's rest direction, so arms can hang from a T-pose bind pose),
  twist_lower / twist_upper, friction_scale, drive_scale.
- start_state animated | simulated | powered. Animated: kinematic hitboxes that
  follow the animation (rays report the bone entity hit). Simulated: physics
  moves the bones. Powered: drives pull the bodies to the animation.
- joint_friction (N m) - 1-3 floppy, 5+ stiff. self_collision keeps arms out of
  the chest; disabled_collisions lists pairs that never collide.
- drive {local_frequency, local_damping_ratio, world_frequency, ...}: local
  drives turn joints to the animated pose; world_frequency > 0 keeps a powered
  ragdoll standing.
- Scripts switch it: RagdollComponent.Simulate / Power / Recover(blendTime),
  SetBoneSimulated(bone, true) for a limp limb, AddImpulse(body, impulse, point),
  AddVelocity(change), AddAngularVelocity(angularVelocity, pivot) to roll the
  whole body over, GetRecoveryPose to place a get-up animation.
- physics_world (play) reports each ragdoll's state, speed and rest time;
  {"ragdoll_bodies":true} adds every body's last step position (physics), the
  position the drawing interpolates to between the last two steps
  (interpolated), and its drawn bone. Compare drawn with interpolated:
  physics runs up to one step ahead by design. A simulating body at weight 1
  is drawn turned as interpolated (turn near 0); only the root bone also stands
  at that position, the others keep their bone lengths.

## Destructible

Breaks the Model on its entity into the pieces of a Destructible asset, a
.destructible made from that model (assets skill, "Destructibles": how it is
cut). The quickest way: add the component to the entity that draws the model,
then call physics_destruction {"entity_id", "action":"make_from_model"} in
edit mode (the Inspector's Make From Model button): it sets the asset that
cuts the entity's mesh, made beside a project model or in
app:/data/Destructibles for a built-in shape, and entities drawing the same
mesh share it. Or make the asset with assets_create_batch
{"items":[{"type":"destructible","model":"Props/Crate.fbx"}]} (in the editor:
Make Destructible in a model's right-click menu in the Content Browser) and
set asset to the .destructible key. The component makes
the object's collision from the pieces, so the entity needs no Physics
component. Whole, the object costs what a static model costs. It breaks only
while playing.

- asset: the Destructible. mass: kilograms of the whole object, shared among
  the pieces by their size.
- material: a physics material - friction, bounce, and fracture_strength,
  the newton seconds per square meter a bond between two pieces takes before
  it breaks (thin glass about 50, wood about 500, concrete about 5000; damage
  wears it down for good). Its load_strength (pascals, 0 carries any weight)
  makes a part fall under its own weight once what holds it up is broken.
- anchors: none (nothing holds it: it falls and tumbles as one body until it
  breaks, a vase or a crate), bottom (the pieces within anchor_height meters
  of its lowest point hold where they stand, a wall) or static_contact (the
  pieces touching static colliders or terrain hold, a beam between walls).
  Pieces that lose their way to a held piece fall away.
- impact_damage: things that hit the object damage it by their mass and
  speed. Off, only scripts and explosions break it.
- Debris: debris_delay (seconds a broken-off part lies still before it
  shrinks away, 0 keeps resting parts), debris_lifetime (seconds after which
  it shrinks away even if it still moves, 0 keeps it until it rests),
  debris_shrink_time (seconds the shrinking takes), small_debris_volume (cubic
  meters below which parts do not collide with each other, which keeps a pile
  of small pieces cheap). The project setting physics.max_debris_bodies caps
  the parts that move as bodies across the scene; past it the oldest go first.
  The part that keeps half the object's pieces or more is the object itself:
  it never clears away, so a crate that lost a corner stays a crate.
- include_layers / exclude_layers: what the pieces collide with, as on
  Physics.
- break_effect: a prefab placed where a part breaks off (dust, a sound),
  scaled by the part's size in meters; break_effect_lifetime removes it after
  that many seconds (0 leaves it to remove itself). break_event_min_mass is the
  kilograms a part needs to show the effect and raise OnBreak.
- interpolate (on by default) shows broken-off parts between their last two
  physics steps every frame.
- is_intact and broken_bond_fraction are read-only and change only in play.
- Scripts: DestructibleComponent.ApplyDamage(Vector3 point, float impulse,
  float radius = 0) spreads an impulse in newton seconds over the bonds within
  radius meters (0 reaches the piece nearest the point); the overload with a
  Vector3 push (newton seconds) throws the parts it breaks off with it.
  ApplyDamagePerArea(point, impulsePerArea, radius) deals newton seconds per
  square meter, as an explosion does; Shatter() breaks every bond and
  pushes the pieces gently apart; Repair()
  makes the object whole again. isIntact, brokenBondFraction, pieceCount and
  detachedPieceCount read its state. Damage takes effect at the end of the
  next physics step, and calls in edit mode do nothing. Physics.Explode
  damages destructibles too.
- ScriptComponent.OnBreak(DestructibleBreak b) runs on the scripts of the
  destructible's entity for each part that breaks off: b.entity, b.position
  (its center of mass), b.velocity, b.mass, b.volume and b.pieceCount.
- physics_destruction {"entity_id", "action":"stats"} reads one in edit mode
  or play: its asset, pieces, bonds, whether it is intact, the bonds that
  broke, broken_off_parts and detached_pieces (the parts that broke off and
  are still there, and their pieces), and once it is hit its islands, debris
  and debris bodies. Debris is what clears away and counts against the debris
  budget: a broken-off part something holds is not debris. In play, action
  damage {"point", "impulse", "radius", "push"}, damage_per_area
  {"point", "impulse_per_area", "radius"}, shatter and repair act at the next
  physics step; read stats after it.
  physics_world counts the scene's destructibles, the broken ones and their
  debris bodies. editor_wait_for {"entity_id", "component":"Destructible",
  "name":"is_intact", "op":"changed"} waits for the first break.

## Character Controller

The component for a walking player or NPC. It is mutually exclusive with
Physics - an entity has one or the other.

- It is a capsule: radius and height (both caps included) in metres, center
  offset from the entity origin. Fit it to the character's mesh bounds.
- step_height is the tallest ledge it climbs without jumping; slope_limit (0-90
  degrees) the steepest walkable slope.
- include_layers / exclude_layers take layer names (from the project's
  layer.layers setting), indices, or "everything" / "nothing".
- It does not move by itself and forces do not push it: a script drives it with
  CharacterControllerComponent.move / jump every frame. Start from
  engine:/data/scripts/samples/SampleCharacterController.cs (scripting-api).
- It pushes the dynamic bodies it walks into with at most push_strength newtons
  (500 by default, a crate of about 80 kg; 0 pushes nothing).
- ApplyImpulse in a script knocks it back: the sideways part slides it along and
  slows down on the ground by knockback_friction m/s per second.
- is_grounded, ground_entity, ground_normal and velocity are read-only and only
  meaningful in play mode - read them to check a jump, a fall or what it stands on.
- interpolate (on by default) places the entity between its last two physics
  steps every frame, so it moves evenly at any frame rate: its transform trails
  the controller's own position (script property) by at most one step. Writing
  the transform's position or warping still teleports at once. Turn it off only
  to read raw steps.

## Animation

Set animation to a clip asset key (clips are generated next to imported
skinned meshes, e.g. "app:/data/Models/X/Run.anim"), auto_play true - or
controller to an animation controller asset (.actrl: parameters, layers, states,
transitions, Any State, exit times, tags) for anything that reacts to gameplay.
Scripts and animation_set_parameters {"entity_id", "values", "triggers"} drive the
controller; animation_get_state reports each layer's state, state_time and
transition plus the blended clip curves - the proof a trigger took. The
animation skill walks the whole chain (import, retargeting, root motion,
controllers, IK, verification).

- Clips from another source file play through retargeting_mode "name_based"
  with pose_retargeting "rest_aligned": bones are matched by name (also across
  FBX namespaces: "mixamorig:Hips" binds "mixamorig1:Hips") and each pose is
  mapped rest to rest, so files with other axes, units (an FBX in centimeters)
  or proportions play correctly. Bones whose names differ are matched by
  humanoid role, found from each skeleton's shape (Mixamo, Rigify, VRM, Biped,
  Character Creator, Daz, KayKit-style rigs all map):
  animation_get_humanoid {"entity_id"} shows a model's roles, {"clip"} the roles
  of the skeleton a clip was made on. Rests in other poses (T-pose against
  A-pose) need retarget_pose "t_pose"; retarget_pose_offsets turn a
  character's limbs clear of its body; roles found on the wrong bone are set
  in the model file's import settings (rig.humanoid_overrides). "copy" only
  suits clips authored on the same skeleton.
  animation_get_retarget {"entity_id", "clip"} reports how a clip binds
  there (matches, unreached bones, rest pose differences) with warnings.
- apply_root_motion moves the entity by the clip's root node (the skeleton's
  root bone, or the hips when it has none). An entity with a Character
  Controller is moved through it in play mode, so the motion collides. Per clip,
  the import settings root_motion decide what moves the entity and what stays
  in the pose: keep_position_y / keep_position_xz / keep_rotation keep that
  part in the pose; keep_in_place drops the travel of a loop and moves nothing.
  Loops a script moves itself (locomotion, jumps) want keep_in_place; attacks,
  rolls, climbs want their travel extracted. Only the turn about the up axis is
  ever extracted. Leave apply_root_motion false for in-place showcase loops.
- Clip import settings also hold events (name, position 0..1, string / float /
  int parameters, min_weight) and curves (name + keys). A public script method
  named like an event is called when playback crosses it; curves are read by
  name (animation.GetCurve) and can weight an IK component (weight_curve).
- Rig modifiers run after the pose and before skinning, on the bone (or plain
  entity) they sit on: Two Bone IK (target, pole, soften), Chain IK (FABRIK or
  CCD over chain_length bones), Look At IK (target, per-bone turn limits), Foot
  IK (on the model: ground probes, pelvis drop, ground_layers) and Spring Bone
  (secondary motion, colliders). smoothing (seconds) on Two Bone, Chain and
  Look At IK eases the goal toward the target and the weight with it: set it
  when a script swaps or clears the target entity or the target jumps, or the
  limb snaps. weight 0 fades a modifier out; once faded it costs nothing (no
  solve, no ground probes). Rigs of different characters solve in parallel; a
  modifier whose target is another character's bone runs after that character
  and reaches its solved pose. Modifiers on one rig run parents first (a chest look-at before
  the hand IK on that arm). They are non-destructive: in edit mode the solved
  pose is undone right after skinning, so scene_get_entities_batch reads the
  ANIMATED bone positions; in play mode it is held through the render (until
  the next frame animates), so reads may see the solved pose - verify IK with
  captures either way.

## Text (world-space labels)

Text renders in world units: with a ~1m scale entity, font_size 12-20 reads as
a signage label (font_size is read-only while auto_size is on; auto_size_range
[min,max] bounds it then); area [width,height] is the wrap box in meters.
alignment is {horizontal: left|center|right, vertical: top|middle|bottom|
capline|midline|baseline} - name one to change only it. style holds the colors,
outline, shadow and style_flags (["underline","overline","strike_through",
"background","foreground"]). The readable side of the glyphs faces -Z at yaw 0:
a viewer standing on -Z reads it; rotate the entity 180 in yaw for viewers on
+Z.

## Line / Trail

Two components that draw a strip the engine builds every frame, shaded by any
Surface material like a mesh: an Opaque or Dithered material draws into the
G-buffer and takes the scene's light, shadows, GI and screen-space reflections
as a model's surface does, and a see-through one (Translucent, Additive, ...)
draws in the translucency pass, sorted with the particles and the see-through
models. scene_create_batch kinds line and trail make an entity with one. Use
them for one thing an entity owns; many short-lived things are a Particle
Emitter, and a flat picture in the world (a sign, an icon) is a Plane
primitive with a material.

What they are not: they take no decals, show in no reflection probe capture,
light nothing through the GI (they are no part of its scene), and write no
motion of their own, so a fast one can smear a little under Temporal AA. A
material's Object Position, Object Scale and Per Instance Random read no
object on them, and its Order Independent and Write Velocity settings do
nothing.

Shared by both:
- material: a Surface material. Unset, they draw the engine's strip material
  (engine:/data/materials/strip.mat: the strip's colour, dithered by its
  alpha). A Decal or Post Process material draws the strip material too, and
  the project audit reports it.
- material_overrides: this renderer's own values of that material, shaped as
  the emitter's and named as the material names them. With the Standard
  material: {"textures":{"Color Map":"app:/data/Textures/rope.png"}},
  {"parameters":{"Base Color":[1,0.5,0.2,1]}}; a name with null reverts it.
  The strip material has no parameters and no textures. Set material before
  material_overrides.
- Draws: the components whose Opaque or Dithered materials hold the same
  values (one material, or equal overrides of it) share one draw, however
  many there are. Each one with a see-through material is a draw of its own.
- casts_shadow (default true): the geometry casts when its material does - an
  Opaque one (an Opacity Mask clips the shadow), or a see-through one whose
  Cast Shadow is Dithered. The engine's strip material is Dithered and
  casts none: give a rope the Standard material
  (engine:/data/materials/standard.mat) or one of your own.
- sort_priority: where a see-through material draws among the other
  see-through renderers, lower first, then far to near.

Line (lasers, ropes, cables, lightning, aim arcs, paths, outlines):
- points [[x,y,z], ...] in the entity's space, or the world's with world_space
  true; loop true joins the last to the first. A line draws its first 4096
  points.
- strip {...} shapes it (below). A script moves the points each frame for a
  laser or a rope; in the Scene view a selected Line shows a handle on each
  point: a clicked one moves with the gizmo, Delete takes it out, and Escape
  hands the gizmo back to the entity.

Trail (where the entity has been: swooshes, tracers, skid marks):
- time = seconds a point lives; min_distance = metres the entity moves before
  the trail takes another point; emitting false stops new points and lets the
  trail age out, and turned on again it starts a stretch of its own that no
  strip joins to the one still fading. Position 0 of the strip's curves is
  the entity, 1 the oldest point: width_over_length from 1 to 0 tapers the
  tail.
- edge true sweeps a sheet between edge_base and edge_tip (two points in the
  entity's space, a blade's base and tip): a weapon's arc. strip.subdivisions
  rounds it between frames. The edge's length is the sheet's width: the
  strip's shape, alignment, width, corner_vertices and cap_vertices do not
  apply.
- The points are not saved and start over when play begins or ends; a trail
  follows its entity while editing too.

strip (Line and Trail), an object that merges like any nested setting:
- shape flat | rounded (a band shaded as a cylinder: cables, beams) | tube (a
  ring of tube_sides vertices: right from every side and in its shadow).
- alignment camera | local_axis | world_axis with axis [x,y,z]: what a flat or
  rounded band faces (world_axis [0,1,0] lays a path on the ground).
- width in metres (a tube's diameter), width_over_length [{progress,value}]
  scales it along the strip, color_over_length [{progress,color:[r,g,b,a]}]
  is written to the vertex colour (a material shows it through its Vertex
  Color node, as the engine's strip material does). Both are read at every
  cross-section: a two-point laser needs subdivisions for a width that
  swells in its middle.
- uv_mode stretch | tile (one repeat every tile_length metres: the texture
  keeps its size as the strip grows, and on a Trail it stays on the ground it
  was laid on, as a skid mark does) | per_segment. U runs across the strip
  and V along it.
- subdivisions (0-16) adds points along a smooth curve between each pair;
  corner_vertices (0-16) rounds sharp corners; cap_vertices (0-16) rounds the
  ends (any number closes a tube's).

Recipes: a laser is a two-point Line with an Additive unlit material; a rope
is shape tube with an Opaque material and subdivisions 4-6; a sword arc is a
Trail with edge true, time 0.2-0.4 and an Additive material.

## Reflection Probe / Volume / post effects

- Reflection Probe: probe {type, method, capture_offset, intensity, box_data
  {extents, transition_distance}, sphere_data {range}}. Type box with extents
  as HALF extents fitted to the room interior plus transition_distance for the
  blend skirt; type sphere uses range. update_mode once is right for static
  showcases; resolution res_16 ... res_1024. When an object stands at the
  middle of the room and fills the reflections, keep the box on the room and
  move only capture_offset, from the centre along the probe's axes, to a clear
  spot (method static_only; an environment probe ignores it).
- Volume: mode local + extents (half size, from the centre) + blend_distance scopes co-located
  post components (e.g. Bloom) to a region; higher priority wins over the
  global volume. Put Volume and Bloom on the same entity, then raise bloom
  settings.intensity (global default 0.15; a strong local glow zone is
  0.6-1.0). The box turns and scales with its entity. An effect no other
  volume holds fades in over blend_distance and with weight, except auto
  exposure, tone mapping and anti-aliasing, which switch on at once.
- Post effects (Bloom, GTAO, SSR, Temporal AA, Auto Exposure, Global
  Illumination, ...) have enabled and a nested settings object, as the
  Inspector groups them: {"settings":{"intensity":0.8}}.
- Camera: camera {projection_mode, field_of_view, orthographic_size, near_clip,
  far_clip}, include_layers / exclude_layers. The projection settings are
  inside camera: {"camera":{"field_of_view":50}}.
- Audio Source: clip, volume, pitch, loop, bus, priority, spatial; is_playing
  (read-only) tells whether it plays in play mode. A spatial source gets
  quieter over range [min,max] metres by its falloff: linear, logarithmic (as
  sound does in the open; use a range of 1 to 50 or more) or custom, which
  follows falloff_curve (0 = min, 1 = max). volume_rolloff scales the first
  two. The clip must be in mono: a stereo clip plays at one volume everywhere.
- The project hears audio.max_voices sounds at once (settings_set). Past it,
  higher priorities are kept, then the louder ones. A source that is not heard
  plays on and comes back; give music and speech a higher priority.
- Video Player: clip (a Video Clip key: .mp4, .m4v or .mov), target (a Render
  Texture key, .rtex, that a material's texture or a UI image shows), auto_play,
  loop, speed (0 to 4), audio_source (an entity id whose Audio Source plays the
  video's sound; null = no sound); is_playing (read-only). It decodes in play
  mode only, on the graphics processor, and in a browser build in the page's
  video element; OpenGL alone decodes no video, and the clip's inspector says
  when this device cannot play a clip. The player starts, pauses, stops, seeks
  and loops its Audio Source with the video and plays it at the video's speed;
  while the sound plays, the video keeps to it.

## Decal / Post Process Materials / masks

- Decal: material (a Decal material), material_overrides (its per-decal
  parameters), size [w, h] and depth in metres, opacity, sort_order (higher
  draws over lower), receiver_layers (the layers of the models it lays onto;
  everything by default), angle_fade [start, end] degrees (60-85: walls a floor
  decal reaches fade out), fade_screen_size, max_distance, and in play
  lifetime, fade_in, fade_out, remove_after_fade. It projects along the
  entity's forward axis (-normal of the surface): scene_place_decals_batch
  sets that up.
- Model: receive_decals (Auto: every model but a skinned one; On; Off for
  water, glass and characters), post_process_mask (1-255: post-process
  materials find it by that value, also through walls; 0 none) and
  sort_priority (where its translucency-pass surfaces draw among the other
  see-through surfaces and particles: lower first; equal values far to near).
  Its levels of detail switch by size on screen: lod_screen_sizes holds the
  share of the view's height at which each level takes over from the one
  before, level 0 first (empty: 1.0, 0.3, then half of the one before, or
  larger where a level looks the same as full detail sooner), and below
  cull_screen_size nothing draws (0 never hides it).
  A mesh with morph targets (blend shapes) gets one weight per target: 0 is
  the rest shape, 1 the target's full shape, values past 1 or below 0 are
  kept. Set them with scene_set_morph_weights_batch {"items":[{"entity_id":
  "<id>","weights":{"Smile":0.8,"BlinkLeft":1}}]} (reset true first returns
  every target to its mesh default); assets_get_mesh_info lists the targets.
  A playing clip with curves named like the targets sets them again each
  frame. Each weight that changes is a prefab override by its target's name.
- Post Process Materials (on a Volume or a Camera): entries [{material, weight,
  enabled, material_overrides}]. Entries of one material in overlapping
  volumes blend their weights and parameters by the volumes' contributions; a
  camera's entries apply after every volume's.
  scene_set_post_process_materials_batch and
  scene_remove_post_process_materials_batch edit them, one undo step a call.

## Terrain

- scene_create_batch kind "terrain" makes a flat 512 m terrain centred on the
  origin, ready to sculpt and paint: the project's starter material (a Terrain
  Layers graph) and layers Grass, Dirt, Rock and Snow, copied into
  app:/data/Terrain/Starter the first time. Its first sample (its corner) is
  at the entity's position; it lies along X and Z and ignores rotation and
  scale. Terrain: layout {sample_spacing, tile_quads (32-1024, a
  power of two), tiles_x, tiles_z, height_min, height_max} (rows Sample
  Spacing ... Highest Height), material, layers, patch_quads, detail_distance,
  casts_shadows, collision, physics_material. bake_key is saved, never set.
- Modifier components shape the terrain above them in the hierarchy, else the
  smallest terrain whose extent holds their entity (parent them to their
  terrain where terrains overlap), each a rectangle of size [x, z] metres
  centred on it, applied by modifier.order (lower first): Terrain Heightmap (heightmap image, height_offset,
  height_scale, blend replace / add / max / min, falloff), Terrain Flatten
  (to the entity's height; mode flatten / raise / lower, falloff), Terrain
  Noise (noise {amplitude, wavelength, octaves, seed, falloff}), Terrain Hole
  (mask, optional), Terrain Paint (layer index, weight_map, strength,
  falloff). The editor bakes after each change; the terrain follows a moment
  later. Holes let bodies through.
- layers: [{name, albedo, normal, size, roughness, normal_strength, physics,
  rotation, break_up_tiling, far_size, far_distance}], at most 32; albedo's
  alpha is the height the layers blend by. size is metres a repeat; rotation
  (degrees) turns the textures; break_up_tiling hides the repeat with a second
  read at shifting offsets; far_size (0 off) is metres a repeat from
  far_distance on, blending in from half that. physics is a
  physics material: where the layer is painted most, the ground has its grip
  and bounce, cell by cell; TerrainComponent.
  TryGetLayer in C# names the layer under a point, such as a cast's hit. Only a material with
  a Terrain Layers node (its Material Attributes into the Surface Output)
  draws them; every layer's textures take the first layer's size and format.
  The node's Side Projection (1, the default) reads steep slopes from the
  side so their textures do not stretch; left at 1 it is off at Low Material
  Quality (phone and web starting profiles). A layer whose texture does not fit
  draws flat and says why at its Albedo or Normal row in the Inspector.
  Terrain Layer Weight (layer index; 0 to 1 painted, before the height blend)
  and Terrain Coordinates (metres from the terrain's first corner, x and z)
  give a terrain's own graph masks and places for textures of its own; a
  graph with any of the three is a terrain material, which meshes do not draw.
- A mesh blends into the terrain under it with the Terrain Surface node (the
  terrain's surface there) and Height Above Terrain (metres over the ground;
  10000 where there is none): Blend Material Attributes of the mesh's own
  surface and Terrain Surface, by saturate(1 - height / blend height). Such a
  graph keeps to 11 textures, and the mesh casts the default shadow.
- terrain_brush {entity_id, mode raise / lower / smooth / flatten / erode /
  ramp / noise / hole / paint, points [[x, z], ...], radius, strength,
  hardness, layer, terrace_step, talus_angle, noise_size, invert,
  seconds_per_point} sculpts, cuts or paints as one stroke and one undo step,
  as the Scene view's terrain tool does; its images go to
  app:/data/Terrain Layers. ramp lays a slope from the first point to the
  last; invert works the brush the other way (Shift in the Scene view).
- A deploy ships terrains baked: the modifiers and the images only they read
  stay behind (the Content tab says "Used by terrain modifiers"), and a
  profile with GI off ships no terrain GI data.
- scene_raycast hits terrains, so cast down to put things on the ground.
- Plants and stones scattered over a terrain belong in a Foliage component
  (next section), not one Model entity each.

## Foliage

- A Foliage component (on any entity, usually a child of the terrain) draws
  thousands of plants and rocks without an entity each: types (the palette, a
  list of Foliage Types), instances (the store of placed plants, made at the
  first paint in app:/data/Foliage), density_scale (0 to 1: the share drawn,
  thinned by each plant's fixed rank, so a lower value keeps a part of what a
  higher one keeps), distance_scale (how much farther every type is drawn),
  casts_shadows, bodies_bend_plants and plants_collide (both on by default:
  off, none of its plants lay over or collide, whatever their types say). The
  plants are in the entity's space: moving it moves them.
- A Foliage Type (.foliage, assets_create_batch with type foliage_type; edit
  with assets_set_properties_batch) is one kind of plant: mesh (any imported model, its
  levels of detail from its import), materials (one per slot; empty slots
  draw the mesh's own), lod_screen_sizes (as a Model's), cull_screen_size,
  fade_width (the share of a size over which levels dither into each other and
  a plant dithers out, so nothing pops), max_distance, casts_shadows,
  shadow_distance, and how a brush places it: scale_range, random_yaw,
  align_to_normal, sink (metres along the up axis at scale 1), base_radius
  (metres at scale 1: on a slope a plant also sinks as far as the ground falls
  across its base, so a rock's downhill side meets the ground, and none goes
  where the ground under its base is too uneven, such as a sharp ridge), min_spacing,
  density (plants per 100 square metres at a brush density of 1; a denser
  brush also divides min_spacing by the square root of its density), max_slope. Ground cover reaches
  further for the same cost with thinning_screen_size: below it the plants thin
  out on their way to cull_screen_size, where thinning_keep (0.05 to 1) of them
  are left, and the ones left grow wider so the ground stays covered (a type
  with use_impostor does not thin);
  ground_blend (0 to 1) is how much of the colour, normal and roughness of the
  terrain under them the last plants take on, so the edge of the grass does not
  show (grass: thinning_screen_size about 3x cull_screen_size, thinning_keep
  0.25, ground_blend 0.8). base_shade (0 to 0.95) darkens a plant's colour
  toward its base, where the plants around it shade it, under every light and
  without a shadow pass; its highlights stay (grass that casts no shadow: about
  0.5; a type with use_impostor is not shaded). canopy_occlusion (0 to 0.95)
  takes that share of the light from the sky and the surroundings from the
  middle of the canopy the mesh's leaf cards fill, falling off from its surface
  inward, so a crown's inner leaves are darker than its outer ones, up close
  and as an impostor; it is their ambient occlusion, so their highlights and
  the sunlight they scatter dim too, while the sunlight falling on them is
  left to the shadows (trees and bushes about 0.5 to 0.7;
  the canopy of a plant without separate leaf cards is the whole mesh). The sun Light's contact_shadow
  adds the blades' own small shadows on the ground. How it sways in the scene's Wind: wind_bend (0 to 2; grass 1,
  shrubs 0.5, trees 0.2, rocks 0), wind_stiffness (0 to 0.95: the share of
  the plant from its base up that does not lean; trees about 0.4),
  wind_flutter (0 to 1), wind_branch (Branch Sway, 0 to 1: branches and leaf
  clusters sway on their own, the more the farther they hang out from the
  trunk) and wind_distance
  (metres past which it stands still; 0 as far as drawn). interaction_mode is
  how far its plants lay over away from the dynamic bodies, characters and
  falling ragdolls that pass through them while the game runs, wind or none:
  automatic (the default) for a plant with a wind_bend above 0, in full up to
  1 m tall, less up to 3 m and not at all from 3 m (its height at the middle
  of scale_range, by the mesh's detail_bounds), so grass, ferns and shrubs bend
  and rocks and trees do not; custom by interaction_amount (0 to 1, 0 at
  first: grass, ferns and low shrubs about 1, taller shrubs less, trees 0).
  wind_stiffness holds the lower stem upright against bodies too. They stand up again
  over the project setting graphics/foliage interaction_recovery (1.5 s; 0 lays no plant
  over), and so do the plants along the way they went. Where more than 32
  bodies and trail runs reach a view's plants, the ones nearest its camera
  bend them; a character bends them as its capsule, a body of one sphere as
  that ball, any other body (kinematic ones too) as the capsule along the
  footprint of its shapes. Their shadows lay over with them within the Shadow
  Wind Distance for plants that reach 4 m or less, as wind sways them; the
  velocity buffer does not see a bend. use_impostor draws a
  far plant as an impostor (one quad showing the mesh baked from
  impostor_frames x impostor_frames directions, at most 16, each frame
  impostor_frame_size texels and the atlas at most 4096) below
  impostor_screen_size, and below far_impostor_screen_size (0.02; 0 for none)
  its cheaper far form, the frame nearest the view instead of a blend of three;
  foliage_bake_impostor {types} saves each type with
  use_impostor on, queues the bakes and lists what is still pending (call it
  with no types until that list is empty). far_canopy (on by default) keeps a
  leafy type's forests past where its plants stop drawing, as a canopy over the
  terrain in the colour its impostor's bake gives it. collision (automatic,
  none, trunk or convex) makes its plants collide while the physics runs:
  automatic (the default) is trunk for a plant (one with a wind_bend, leaf
  cards or a material with the Foliage shading model) from 3 m tall and none
  below, trunk too for anything 3 m tall on a trunk at most a quarter of its
  width (a tree whose leaves are part of its mesh), and convex for anything
  else (rocks, stumps, logs) from 0.25 m tall and none below, by the same
  height as interaction_mode, so a changed scale_range changes what Auto picks
  for plants already placed; Auto picks only a trunk or hull the mesh's
  compile found, and none while a material that decides it still loads;
  trunk is a capsule
  where the mesh's trunk stands, up to half its height or to where its leaf
  cards start if higher (trees);
  convex is the convex hull of the mesh (rocks, stumps; not a set of separate
  stones, which one hull would join). The colliders are made only near
  dynamic bodies, characters and falling ragdolls, and released when they
  leave; a ray, a cast or a collision callback that meets a plant reports the
  Foliage entity (a body among several of its plants has one contact with it),
  sensors do not report plants, a ray far
  from every body passes through the plants, a plant hidden while playing
  collides no more from the next frame, and the plants Around Camera rules
  grow never collide.
  assets_get_mesh_info's trunk_bounds shows the trunk a mesh's compile found.
- Wind (wind_component): the scene's first active one bends grass and sways
  plants: direction (degrees, 0 = +X, 90 = +Z), speed (m/s: 2 breeze, 6 fresh,
  12 strong), gust_strength (0 to 1), gust_size (metres across the waves that
  roll over grass) and turbulence (0 to 1, flutter). Without one nothing sways;
  a paused game's wind stands still. The clouds drift the way it blows, at the
  Skylight's cloud_speed; the Skylight's cloud_wind_direction is for scenes
  without a Wind. Plants within the project setting
  graphics/foliage shadow_wind_distance (15 m; phones and browsers start at 0)
  sway in their shadows too, and so do small plants whose material animates
  them (World Position Offset, Opacity Mask) or that bodies lay over, wind or
  none.
- A Foliage component scatters types over the Terrain of its entity (or of its
  nearest parent with one) with placement_rules [{type, mode, layer, every_layer,
  density, slope {min, max}, height {min, max}, cluster_size, cluster_cover,
  outside_clusters, seed}]: layer counts from 0 in the terrain's Layers list (as Terrain Paint),
  density is plants per 100 square metres where that layer covers the ground,
  slope is degrees from level, height metres in the terrain's space. mode
  around_camera grows the plants around each view's camera out to the type's
  max_distance (60 without one), never stored: grass, ferns, flowers. mode
  generated places them into the store with foliage_generate {entity_id}, which
  replaces the plants the rules placed before and keeps painted ones (one undo
  step; at most 2 million plants). Generated plants erased by hand stay out of
  later Generates and those moved by hand stay where they were put;
  foliage_generate {entity_id, restore_erased: true} grows them again where the
  rules place them; foliage_generate {entity_id, background: true} grows them on a worker thread and returns at once (foliage_stats
  says generating until they are in the store). A rule's plants come from the rule itself, so
  editing one rule leaves the others' plants in place. Rules with the same seed
  and cluster_size share their clusters (a lower cluster_cover keeps to the
  heart of a higher one's): a forest's saplings and dead wood grow in its
  groves. outside_clusters grows a rule where its clusters leave the ground
  bare: with the forest's seed, cluster_size and cluster_cover, meadow grass
  keeps out of the forest. Project settings
  graphics/foliage density_scale and distance_scale scale every component
  (phones and browsers start lower).
- foliage_paint {entity_id, points [[x, z], ...], radius, density (0 to 10),
  types} paints one brush stroke on the terrain under the points, as the Scene view's foliage
  tool does; foliage_paint {entity_id, instances [{type, position, yaw_degrees,
  scale, up}]} places plants exactly. foliage_erase {entity_id, points, radius,
  types, ids} removes them (while playing it hides them until play stops).
  Each call is one undo step. foliage_query {entity_id, center, radius, limit,
  shape} lists the nearest plants with their ids (shape column: at any height); foliage_stats {entity_id} counts them
  by type, counts the generated plants erased or moved by hand, names the selected plant (selected_plant), says whether the
  generated plants are what the rules grow now
  (generated_plants: current, out_of_date, unknown) and what they take on the GPU.
- One plant: foliage_pick {entity_id, origin, direction, select} finds the plant a world ray meets first among
  those the Scene view's camera draws, as a click in the Scene view's foliage tool (Select) does; foliage_select {entity_id, id} selects it (the view outlines
  it, its gizmo moves, turns and scales it, Delete removes it); foliage_edit_plant {entity_id, id, position,
  yaw_degrees, up, scale} moves it as one undo step (it keeps its id; a generated plant moved by hand stays where it
  was put when the rules generate again).
- In C#, FoliageComponent.FindInstances(center, radius, limit, type, shape)
  returns the drawn plants nearest first (id, type, position, rotation, up,
  yaw, scale); FindType(name) and GetTypeName(index) name the palette's types;
  HideInstance(id) hides a plant (a felled tree) until play stops, in a game
  until the scene loads again; isLoaded says the placed plants can be read.
  The plants Around Camera rules grow are not instances and are not found.
- foliage_convert {entity_ids, foliage_entity_id} turns Model entities into
  instances (one type per mesh, materials and LOD Screen Sizes, made beside the
  mesh with the model's Cull Screen Size) and deletes them, as the Hierarchy's
  Convert to Foliage does.
- stats_get counts each view's foliage {drawn, draws, cells, gpu_triangles}:
  plants drawn (once a submesh), draws, cells that passed the cell tests, and
  the triangles of the plants culled on the GPU, which draw.triangles includes
  (read back: call twice a few frames apart). A forest's cost follows the
  plants in view, not the plants placed.

## Do

- Read the schema (scene_list_components {component}) before writing values;
  enums are strings, not ints.
- Batch all property writes for one feature into one call (one undo step).

## Do not

- Do not set properties on a component that does not exist yet - the tool
  errors instead of adding it for you.
- Do not guess semantic fields (units, enum names); check the schema or read
  an existing configured entity with detail "components".
