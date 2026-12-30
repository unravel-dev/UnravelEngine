# GI reference

Global illumination: the mesh distance fields and the global distance field, the surface cache (cards), the
screen probe gather with its radiance cache, the GI reflections, the short-range AO and their temporal filters.
World state, the SDF bake and the CPU card scene live in `engine/engine/rendering/gi/`, the `gi_*` passes in
`engine/engine/rendering/pipeline/passes/`, the shaders in `engine_data/data/shaders/gi/`. The design ports UE's
software ray traced GI (global tracing, Epic and High tiers); "UE" below names the port's reference. The rays
themselves (world, screen, ray lists, triangles, mesh field tables): [ray-tracing.md](ray-tracing.md).

## Contents

- [Gotchas](#gotchas)
- [How it works](#how-it-works)
- [Changing GI](#changing-gi)
- [Measuring GI changes](#measuring-gi-changes)
- [Entry points](#entry-points)

## Gotchas

Contracts:

- `gi_constants.h` and `gi_pass_constants.h` own every GI constant, each row with a unit and a why. Their mirrors
  `gi_constants.sh` / `gi_pass_constants.sh` must match row for row: suite "gi constants" parses both directions.
- Values the C++ hands to shaders as uniforms (`gi_pass::make_settings_uniform`, the quality layouts) do not change
  when only a deployed `.sh` mirror is edited: grep how the consumer reads a value before trusting such a variant.
- Distances are metres. The gather writes rgb = E / pi, pre-exposed and without the GI intensity (readers apply
  `get_gi_resolve_scale`). Its alpha packs the frame count and the fast-update amount the temporal reads back next
  frame (`GiEncodeHistoryAlpha`); it is not a weight.
- Persistent stores (card atlases, radiance cache) hold lighting at the constant `GI_CACHED_LIGHTING_PRE_EXPOSURE`,
  never at a view-dependent scale; per-frame targets and histories are in the view's pre-exposure.
- `surface_cache_system` lives in the context and serves every camera: `update_world` runs once per frame for
  one scene, and `is_world_scene` keeps passes of another scene off its buffers. The global distance field
  belongs to the render view (`surface_cache_view`): one cascade shared by two cameras re-snaps every frame.
- The surface cache (`gi_surface_cache_pass`) is shared too: the frame's first GI camera updates and captures
  the cards; every camera keeps its own object grid and lights the card pages nearest to it.
- The indirect pass takes `GI_RESOLVE` over SSIL by its presence alone. `GI_RESOLVE` and `GI_ROUGH_SPECULAR` are
  published per run (`render_view::tex_publish`): a run without a gather has neither.
- A GI view owns its reflections and AO: SSR steps aside when the GI reflections run (one reflection signal, as
  UE), GTAO / ASSAO when the short-range AO runs. What each buffer holds:
  [reflections-and-occlusion.md](reflections-and-occlusion.md).
- A placement's transform may shear (a rotated mesh under a stretched parent, a skew), so its axes may slant; a card's
  world axes never do (`place_card` in `gi_scene.cpp`), and every reader may project on them. An instance's
  `local_to_world_scale` and `axis_scale` come from `math::get_distance_scale`, never from the lengths of the matrix's
  columns, which let a trace step through a sheared surface. Both are lower bounds: an object's size is its
  `world_radius`. A field's gradient goes to the world by the transposed inverse (`SdfTransformNormal`). Check:
  `tests/visual/transform_skew.py`, the `gi` rows (the mesh fields' hit normals show only in the GI scene debug view).
- Skinned submeshes and translucent materials place no distance field: characters get GI from screen traces only.
  A model drawn by a pose override with GI parts (`model_component::get_pose_override_gi`, a broken destructible)
  places those parts instead: unskinned submeshes of their own mesh, each at its own matrix
  (`surface_cache_system::walk_pose_override_gi`; skill `unravel-physics`, destruction.md).
- A material emitting at least `GI_EMISSIVE_LIGHT_SOURCE_MIN_LUMINANCE` makes its placements emissive light
  sources: cards resident down to one texel and composed into every global SDF level however small. An emitter
  inside a non-emissive placement at most 10x its size (a bulb in its glass) loses the flag
  (`clear_enclosed_emissive_light_sources`). Before attributing what a mover changes, list the emissive
  children under it.
- Objects whose bounding sphere is at most max(`GI_GLOBAL_SDF_MIN_OBJECT_RADIUS`, 0.5 voxel) stay out of the
  global SDF (`SdfGiCascadeKeepsInstance`) unless they are emitters; `scene.detail` scales the radius.
- Open one-sided meshes bake signed by a backface vote. Two-sided materials and doubled sheets bake unsigned shells
  that the global clipmap composes as zero-thickness sheets (`SdfInstanceWorldDistance` with `sheet`, in C++
  `sample_mesh_sdf_sheet`): a new reader of the clipmap assumes sheets have no thickness.
- A mesh field's band reaches `mesh_sdf::encode_range` of its voxels, so a finer field reports distances over a shorter
  reach, which degrades every reader of a distance (clipmap compose, sphere-trace steps, soft shadows): a finer voxel
  and a wider band are one storage-format change.
- Walls thinner than the global SDF voxel (19.8 cm at level 0) are where light leaks; a sealed room must stay
  black at every wall thickness the test scenes hold.
- Every card lookup at a distance-field hit (the radiosity, screen probe far-field, radiance cache and reflection
  rays, and the reflection feedback) faces the field's normal, also for a ray that meets a surface from inside its
  expansion: turned toward the ray, it takes a thin wall's far face and lights a sealed room. Only the debug views
  turn it toward the camera.
- A marking point of the radiance cache (`surface_points`) takes the finest clipmap that covers it, as a lookup does: one
  meant for a coarser clipmap sits where the finer one does not reach (`gi_radiance_cache::make_volume_points`). A point
  marks eight probes, so a budget counts probes (`gi_radiance_cache::volume_marks`).
- `camera::get_frustum()` is TAA-jittered: a cache keyed on it never holds with TAA on. Key caches on the
  unjittered projection (`get_projection_unjittered`).
- A GPU readback in the frame loop drains the GPU: `hi_res_reflection_pages` (project setting, off by default)
  waits on one every 16 frames.

Shader codegen (the trace kernels are latency and register bound):

- fxc inlines every call site: keep one call per helper in a trace kernel (near and far as iterations of one loop) and
  the card sampling of the hit loop inline (`GiSampleCard`: a struct return costs registers). Split a kernel when its
  temporaries climb (`dcl_temps` in `shaderc --disasm`): registers, not loads, set the cost of the hit shading.
- In the large compute kernels a semantically dead edit can change the image through codegen: bisect by
  measurement, keep live ranges short, prefer removing structure to adding it.
- Debug taps live in the debug and visualize shaders (`fs_gi_scene_debug.eshader`, `fs_gi_visualize_screen.eshader`,
  the `visualize` variants); diff the compiled production shader after adding a view.
- Small dispatches into one volume serialize, each with its own tail: count them before splitting one to rebind a
  resource.

## How it works

Frame order (`pipeline_gi.cpp`):

1. Prepare (`run_gi_scene_passes`): `surface_cache_system::update_world` walks every model and terrain, visible or
   not, into the instances, the SDF atlas residency, the light buffer and the cull grid; then the view's
   `surface_cache_view::update` snaps and composes the global SDF (on the GPU in `gi_clipmap_compose_pass`).
2. Lighting (`run_gi_pass`): `run_gi_surface_cache` places, captures, schedules and lights the cards (direct,
   radiosity). `gi_gather_pass::run`: probe placement, adaptive probes, radiance cache update, ray generation
   (importance sampled from last frame's history), the trace (screen, then global SDF, then hit shading from the cards;
   past the near field rays hand off to the radiance cache), composite, probe filter, SH, border, short-range AO,
   integrate + temporal. `gi_reflection_pass`: screen trace, distance field trace, resolve, temporal, spatial +
   composite over the gather's rough specular.

Sizes and budgets, each with its why: `gi_pass_constants.h`, `gi_constants.h`, `gi_project_settings.h`. The ones that
explain a picture (Epic tier): global SDF level 0 spans 50 m (19.8 cm voxels), the outermost of 4 levels 400 m (200 m
from the camera); a screen probe every 16 px (High 32); radiance cache cells of 1.04 m at the finest clipmap; a pixel
below roughness 0.4 traces a reflection ray, a rougher one reads the gather's rough specular up to 0.8.

What refreshes each store:

- Global SDF: a level re-snaps with its camera. An edit recomposes partial boxes, level 0 every frame and the others
  staggered; one past `GI_CLIPMAP_MAX_PARTIAL_INSTANCES` or `GI_CLIPMAP_MAX_PARTIAL_FRACTION` recomposes the level, at
  most once per `GI_CLIPMAP_EDIT_THROTTLE_FRAMES`. A full rebuild takes `distance_field.levels_per_update` levels a
  frame, finest first.
- Card captures: when a card is allocated (new, or its resolution changed), when a material edit reaches it
  (`render_interest::gi_card_capture`, `gi_card_direct`; per-instance values at most every 30 updates), and the oldest
  pages with `card_capture_refresh_fraction` of the budget.
- Card lighting: `gi_scene::schedule_lighting` takes the oldest and nearest pages first within a tile budget for the
  direct light and one for the radiosity. Direct lighting keeps no history: a page lit since its last invalidation is
  skipped, so an input it reads must invalidate in `gi_surface_cache::collect_direct_lighting_changes`, which
  relights a local light's reach before and after a change and every page for the changes named there. A light with
  a Max Draw Distance fades in `indirect_fade_steps` steps with the nearest camera that asks for the GI, so a moving
  camera relights its reach once a step and not every frame. `light_eyes` counts a camera that skips frames in every
  one: a list packed for part of the cameras would switch lights on and off.
- Radiance cache: this frame's screen probes mark the probes they read. A new probe traces the frame it appears, up to
  `GI_RADIANCE_CACHE_MAX_TRACES` a frame; the update budget re-traces the others oldest first; an unused probe keeps
  its slot `GI_RADIANCE_CACHE_KEEP_FRAMES` frames. A global lighting change (`has_global_lighting_change`) rebuilds it.
- Gather temporal: at most `GI_TEMPORAL_MAX_FRAMES` / sqrt(update speed), halved while editing. Rays whose hit moved
  shorten the history (the fast update). A camera cut or a global lighting change starts it over.
- A camera without GI releases the surface cache, the radiance cache and its distance field; they rebuild when
  GI returns.

Radiosity:

- Radiosity and screen probe rays fade hits within one voxel of the start (`rt_self_lighting_fade`): that close, the
  object grid lookup also finds the outward faces of walls meeting at a corner, and a sealed room fills with light
  along its edges.
- A radiosity probe's first SH band takes the cosine at the probe's normal (`GiRadiosityProbeBasis`): with the plain
  basis a floor lit from a vault loses light at every bounce. The radiosity probe view (`fs_gi_visualize_probe`) is the
  irradiance only where its sphere faces the probe's normal.
- Check a radiosity change in a closed grey room lit only through an opening, against the path tracer
  (`viewport_set_path_tracer`), and in the test-suite scene's sealed rooms.

Detail Sun Shadows (`scene_settings::detail_sun_shadows`, off by default):

- On, the sun's shadow on the cards is traced through the meshes' own fields (`cs_gi_card_sun_shadow.eshader`). Off, the
  sun's ray through the global SDF closes openings narrower than about two voxels and slips past walls thinner than one,
  and the radiosity spreads that light through a sealed room.
- Each camera lights the pages nearest to it with its own volume's value. Switching it relights every page; a sun that
  moves every frame does so every frame.
- Expected: the mask's edges blur by a card texel against the raster's shadow, and the GI Scene Direct view shows grazing
  floors' texels shifted toward the camera.

Plants' canopies:

- Plants are neither SDF instances nor cards: a camera running GI keeps a volume of their leaves' extinction
  (`foliage_gi_canopy.h`). The screen probes' far field, the radiance cache's rays, the radiosity and the fog volume
  multiply what they find by `GiCanopyTransmittance` (`gi/gi_canopy.sh`), and the card direct lighting dims every
  shadowed light by it. An includer without `GI_CANOPY_STAGE` passes freely, as the reflections do (no stage left).
- A viewer's new canopy relights the cards whose lights pass through its old or new box (taken as moved occluders).
- Plants under `FOLIAGE_GI_MIN_HEIGHT` stay out, and a device whose foliage stores are textures has no canopy.
- A plant's Canopy Occlusion darkens its own crown in the G-buffer on top: a type tuned without GI may want less of it.

GI in the volumetric fog (`cs_fog_gi.eshader`, `fog_pass::wants_gi_volume`):

- In a run that gathers GI, a volumetric fog with Global Illumination on (`volumetric_gi`, on by default) takes its
  ambient light from a GI fog volume in place of the sky's SH, so walls keep sky light out of rooms. Probe captures,
  views without GI and the analytic fog keep the sky; the GI light fades to it at the end of the Volumetric Distance.
- The volume traces as the radiance cache's probes do (`GiTraceRay`, `gi/gi_trace_ray.sh`): change it there for both.
- A GI diffuse intensity of 0 makes the fog dark, not sky lit. The volume keeps no history: the froxels' Temporal
  History smooths it.
- Its views `Fog/Hi-Z Farthest *` are made whenever the volumetric layer may run, so the view layout stays fixed.

Settings: per volume, `gi_settings` on the Global Illumination component (groups diffuse, reflections,
ambient_occlusion, scene, distance_field; the quality knobs follow UE's quality formulas); per project,
`gi_project_settings` (High / Epic tiers as UE's scalability levels, atlas sizes, card budgets).

## Changing GI

- Port from UE's scalability INI at the target level (BaseScalability.ini), not the CVar default, and cite the line.
  When a change makes the engine do what UE does, rewrite the affected tests to UE's behavior instead of bending their
  inputs. A bias UE shares (the downsampled reflections at quality 0.25 and below read darker) is parity, not a bug.
- The GI converges inside the 10-frame window by cutting per-frame variance; a longer accumulation is the user's call.
- A temporal pass's history is its unmodified resolve; display-only steps (sharpening) write a separate target.
- A new setting changes the output on its own at the shipped defaults, or it replaces the overlapping one.
- Before proposing anything stable in screen space (anchors, sample positions), estimate its lifetime in frames
  at real camera speeds against the temporal window.
- Before an instrument takes a texture lane, list every reader of it, the writing pass's own history read included,
  and gate it on its view being shown. A lane that gates the temporal is first read where it must be zero (static scene,
  every intensity).
- An input that changes every frame by design (a moving light, a mover's motion) gets its own change signal:
  folded into a key that resets global state, it holds every store at its reset.
- A cache invalidated by region covers the reach of every sample its cached value read (an occluder between a
  page and its light; a level scroll changes coverage), with a test that nothing beyond the bound changed.
- Key a remedy on the age that carries the artifact (pixel history, probe state, cache): screen-edge probes
  continue last frame's border probe, so they are never young. Make the selection visible before reading an A/B.
- A per-frame operation on a moving boundary (a reveal feather) applies once per pixel: check slow and fast
  motion for compounding.
- Separate the candidate mechanisms with an instrument (answering tier, the trace type bit) before writing a guard. A
  stage-cost variant of an adaptive kernel pins every adaptive input (importance sampling, adaptive probes, budgets)
  in the variant and its base.
- A change to a refresh cadence (placement, cache budget, card lighting budgets, fast update triggers) or to
  where rays hand off (near field, cache start) passes the sealed-room checks before it lands.
- Suites: "gi constants" (it also compiles every GI shader for GLSL, SPIR-V and, on Windows, SM 5.0), "gi bake",
  "eshader files", "render feature shaders", "shader constant tables"; "render change" when capture keys change.

## Measuring GI changes

General A/B rules: skill `unravel-debugging`, measuring.md. Driving the editor: skill `unravel-editor-mcp`. The test
scenes (Sponza, the GI sample project, the sealed-cell test-suite scene) live in projects outside this repository:
confirm the project, the entity count and one capture of the pose first.

Setup:

- A/B inside one launch with `gi_set_experiment_flags`. The bits are listed in `gi_gather_pass.h`,
  `gi_reflection_pass.h`, `gi_surface_cache.h`, `gi_pass_common.h`, `pipeline_gi.cpp` and
  `surface_cache_system.cpp`; bits 0-45 are taken except 6. Isolating bits: 2 no radiance cache, 16 reflection trace
  types, 24 no adaptive probes, 27 freeze the clipmap origin, 28 hold card resolutions, 29 no gather history,
  30 freeze card lighting, 31 freeze residency, 45 no canopy.
- Pin exposure (Auto Exposure min_ev = max_ev) or normalize by the frame mean: the auto exposure follows the GI
  light. Keep total light constant (move an emitter rather than remove it).
- Hide the editor overlays (`viewport_set_overlays`): they draw over debug captures too.
- Judge temporal behavior with vsync on: at 60 fps each frame moves the camera further and a hold counted in frames
  lasts longer. Price a setting at what the user runs (probe spacing, FHD / 4K) and state both: cost scales with probes.

Debug views:

- Pixel boxes belong to one capture size; a probe tile's pitch follows from the capture's scale and the probe spacing.
- Report the clipped share inside the mask and read at two scales (`indirect_diffuse` at scale 0.5 or lower).
- The GI views and `indirect_diffuse` go through the lit image's tone mapper: set Tonemapping to None for linear
  values; never sRGB-decode a capture.
- The GI Scene views show the sky where a ray misses: verify a mask made from a miss value on an open-sky pose.
- Compare the same world point at every distance (the normals view confirms the surface), and run with the radiance
  cache removed (bit 2) before blaming it.
- Screen Probe Frames Accumulated reads the count against the current maximum: full red means the window was
  reached, not convergence.

Metrics:

- Judge a variance reduction by temporal std, not by the mean image.
- Noise under motion is scored against a converged reference at the same pose (park, settle 2.5 s, compare);
  a temporal std under motion measures parallax.
- A census meant to find an error is conditioned on the reference's verdict for the same pixels; a share of rays
  is weighted by the energy it carries.
- A level claim is scored against a brute-force reference of the same model (rays run on to the cascade's
  reach, sky on a miss) at several poses, whole frame and 32 px blocks, never against each variant's own
  converged image.
- A temporal change passes every motion class before it is reported: rest, pure turn, forward walk, walk plus
  turn, the frames after stopping (+8, +16), a reveal jump; each against the old path in one binary with A/A
  repeats (`viewport_measure_temporal`), re-run after every late change.
- Measure GI stability with the TAA camera jitter off and judge the lit image too: the Indirect view overstates
  visible GI noise.
- Sealed cells: the test-suite scene's thick and 5 cm sealed rooms hold no light. Read them at a fixed time since
  launch in a debug view or an HDR readback, never in the tonemapped image. The CPU oracle's sealed-room and thin-wall
  tests in `gi_oracle.cpp` pin the reference.
- Comparing with UE: brightness at a fixed exposure in both engines (a slowed UE world time freezes its eye
  adaptation); UE's indirect diffuse visualization turns screen traces off, so compare with
  `diffuse.screen_traces` off and judge screen traces in the lit view; UE's visualizations go through its
  upscaler, so compare against its AA-off capture.

## Entry points

| Purpose | Path |
|---------|------|
| Frame driver | `engine/engine/rendering/pipeline/deferred/pipeline_gi.cpp` |
| World state, residency, experiment flags | `engine/engine/rendering/gi/surface_cache_system.h` |
| Card scene (CPU), lighting schedule | `engine/engine/rendering/gi/gi_scene.h`, `engine/engine/rendering/pipeline/passes/gi_surface_cache.h` |
| Screen probe gather, radiance cache | `engine/engine/rendering/pipeline/passes/gi_gather_pass.h`, `engine/engine/rendering/pipeline/passes/gi_radiance_cache.h` |
| Reflections | `engine/engine/rendering/pipeline/passes/gi_reflection_pass.h` |
| Tiers, budgets, shared helpers | `engine/engine/rendering/pipeline/passes/gi_pass_common.h` |
| Constants, settings | `engine/engine/rendering/gi/gi_pass_constants.h`, `engine/engine/rendering/gi/gi_settings.h`, `engine/engine/rendering/gi/gi_project_settings.h` |
| SDF bake, clipmap | `engine/engine/rendering/gi/mesh_sdf_baker.h`, `engine/engine/rendering/gi/global_sdf_clipmap.h` |
| Shader core | `engine_data/data/shaders/gi/sdf_common.sh`, `engine_data/data/shaders/gi/gi_surface_cache.sh`, `engine_data/data/shaders/gi/cs_gi_probe_trace.eshader` |
| Debug views, temporal probe | `engine/engine/rendering/pipeline/passes/gi_visualize_pass.h`, `engine/engine/rendering/pipeline/passes/temporal_probe_pass.h` |
| Tests | `tests/tests/suites/gi_bake.cpp`, `tests/tests/suites/gi_oracle.cpp` |
