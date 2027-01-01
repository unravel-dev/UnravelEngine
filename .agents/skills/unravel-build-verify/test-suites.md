# unravel-tests suites

Every engine validation suite runs in one runner, `unravel-tests` (target `tests`, sources in
`tests/tests/`). A first-party library's own suite is in [dependencies.md](dependencies.md);
the browser page's Node tests are in [players-and-ci.md](players-and-ci.md).

## Contents

- [Running](#running), [Parallel runs](#parallel-runs), [Slow suites](#slow-suites)
- Suites: [Rendering and shaders](#rendering-and-shaders), [Materials](#materials),
  [Terrain and foliage](#terrain-and-foliage), [Assets, files and packs](#assets-files-and-packs),
  [Deploy, settings and editor libraries](#deploy-settings-and-editor-libraries),
  [ECS, scenes and math](#ecs-scenes-and-math), [Physics, animation, audio](#physics-animation-audio),
  [Navigation](#navigation), [Input and UI](#input-and-ui), [Scripting](#scripting),
  [Threading and profiler](#threading-and-profiler), [Agent docs](#agent-docs)
- [Visual tests](#visual-tests)
- [Adding a suite](#adding-a-suite), [Writing checks](#writing-checks)

## Running

```bash
cmake --build build/<Config> --target tests
build/<Config>/bin/unravel-tests                        # every suite, in parallel workers
build/<Config>/bin/unravel-tests --suite "fs mirror"    # suites whose name contains the text
```

| Option | Effect (`--help` prints the rest) |
|--------|--------|
| `--case` | only the cases whose name contains the text (`test_round_trip`) |
| `--jobs`, `-j` | worker processes at once; 0 (default) one per two cores; 1 runs every suite in this process |
| `--list` | every suite with its lane, idle timeout and folder name, without booting the engine |
| `--strict` | a missing tool or an expected failure that passes fails the suite (CI) |
| `--no-tools` | without the checks that run shaderc or texturec: the graph and shader checks in seconds |
| `--bench`, `--bench-only` | the benchmarks of `ecs serialization`, `dynamic geometry`, `fs watcher`, `transform math`, `transform parity` and `navigation bench`; `mesh shapes` compiles every shape |
| `--network` | also the checks that reach the internet (`update check`, `sample catalog`) |
| `--committed-shaders` | `eshader files` also checks that the repository holds every shipped shader's compiled files |
| `--single-threaded` | the engine's own option: everything runs on the main thread, as in the browser |

- One suite, or `--jobs 1`, runs in this process and prints as it goes. More than one runs in
  parallel workers.
- The runner exits with 1 when a suite fails, times out or crashes; its last log line counts them
  ("N failing check(s); M suite(s) did not pass"). Skips and expected failures pass.
- Each suite gets an empty `app:` folder of its own, `<bin>/test_results/<suite>/app`; temp files
  go to `<temp>/unravel-tests/<process id>/`, so a Debug and a RelWithDebInfo run at once share
  nothing.

## Parallel runs

The parent starts one worker process per suite and prints one line per finished suite, the whole
output of a suite that did not pass, and a table, slowest first, at the end.

- Lanes (`suite_lane` in `tests/tests/harness.h`): `normal`; `tools` (shaderc or texturec on many
  threads, takes a quarter of the slots); `exclusive` (timing or thread pool checks: run alone, one
  after another, after the rest).
- A worker logs to `<bin>/test_results/<suite>/Log.txt`; its output is kept beside it in
  `output.txt`. The parent itself logs to `<bin>/Log.txt`.
- Nothing waits forever: a watchdog stops a suite that makes no progress (no case starting or
  ending, no check) for its idle timeout and prints the case it was in; the parent stops a silent
  worker a while after that. A slow suite that keeps checking is never stopped. A crash ends only
  its own worker, reported as CRASH with the exit code and the case.

## Slow suites

- Each suite's last time in this tree: `<bin>/test_results/durations.txt`, which every parallel run
  rewrites and orders its suites by. Debug takes several times as long. `fs watcher` sleeps through
  quiet periods.
- The compiles of `eshader files`, `gi constants` and `material graphs` run together
  (`test::run_parallel`) and each prints its slowest jobs: a suite lasts at least as long as its
  slowest single compile. Under `--single-threaded` they run one by one and take hours: run the
  other suites one by one there.

## Rendering and shaders

| Suite | Covers |
|-------|--------|
| `eshader files` | the `.eshader` parser and its errors, variants, compiled files from packs, every shipped shader on every renderer; with `--committed-shaders`, its compiled files in the repository |
| `render feature shaders` | the feature requirement table against the committed compiled compute shaders |
| `render feature support` | which rendering features a device runs, from its capabilities |
| `feature limits` | project feature limits and render scale (`pipeline::apply_feature_limits`) |
| `render view` | texture descs, `gfx::render_view` texture access, the transient texture pool |
| `camera relative` | world positions rebuilt from depth far from the origin, the camera's eye and last frame's, screen points in pixels of the camera's own viewport |
| `camera targets` | Render Textures cameras render into, and where cameras draw on the screen |
| `depth convention` | reversed camera depth in the projections, the shaders' mirror of it, no raw depth test in the sources |
| `texture mip skip` | a texture made from a parsed image without its top mips: sizes, bytes, zero-copy ranges, the tail level |
| `texture residency` | the eviction planner and registry: drops to mip tails, rises, read kinds, accounting, the frame pass |
| `render change` | render change tracking: what an edit changes, per aspect |
| `render culling / batching` | CPU culling and batching, shadow culling |
| `model culling` | what the camera and the shadow casters are culled from (`model_render_records`), held against the components, levels of detail that fade only in view, and the drawn and culled counts of the statistics |
| `model draw records` | what the passes draw of a model (`model_draw_record`, `model_draw_parts`), held against what its component says: rigid, skinned and morphed models, their levels, and what is batched |
| `lights` | a light's color temperature, its draw distance, and the light list the GI reads (`gpu_light_buffer`) |
| `shadow atlas` | where each light's shadow map sits |
| `shadow caching` | what shadow map caching keys on outside the shadow pass, the casters the statistics count as drawn and culled, and the shadow distance measured from the camera the cascades are placed around |
| `cascade placement` | where a directional light's cascades sit (`shadow::place_cascades`): steady sizes and grids, full coverage; how long each is held for a camera that moves (`shadow::held_cascades`) |
| `pre-exposure` | the view pre-exposure's GPU share and uniform layout |
| `fog` | height fog document round trip, volume blending (effects fading with their volume, turned boxes), fog pass parameters, froxel grids |
| `decals` | Decal components: lifetime and fades, box, placement on a surface, receivers |
| `translucency` | which surfaces the translucency pass draws, their order, a model's Sort Priority, its GI points |
| `reflection probe bakes` | how probe bakes share a frame's faces (`probe_face_budget`) |
| `specular occlusion / GTSO table` | the occlusion table against its reference integral |
| `shader constant tables` | no shipped shader indexes a constant table of 16 elements or more at run time |
| `gi constants / reference oracle` | GI constants in C++ against the shader mirror, the reference tracer, GI shader compiles |
| `gi bake / sdf / clipmap` | surface cache bake, distance fields, clipmap invariants |
| `box index` | the boxes models are searched by (`engine/core/spatial`): queries held against a test of every box while things move, come and go, and when a new order is asked for |
| `raytracing backends` | the engine's BVH and Embree (`engine/core/raytracing`) on every backend the build has |
| `world triangles` | the triangles rays are traced through (`engine/engine/rendering/tracing`): the packed rows, each submesh's LODs and their file, the LOD choice, the pool |
| `cluster meshes` | the clusters of meshes (`engine/engine/rendering/clusters`): their levels, that what a view draws of them has no cracks, the ranges and chunks a view leaves out, their file and the deploy step that builds it, the places in their pool, the constants the shaders mirror |
| `mesh shapes` | the built-in shapes (`engine_data/data/meshes`): their compile, and images upright and unmirrored on every side |
| `mesh lods` | generated LODs (`mesh::generate_lods_for_load_data`), Preserve Area for leaf cards |
| `mesh skinning` | baking a skin into mesh load data |
| `skinning palettes` | the CPU side of the skinning palette buffer |
| `instanced draws` | scripted instance draws (`Graphics.DrawMeshInstanced`) |
| `debug draw` | the shapes scripts draw with `Gizmos`: lifetimes, sources, caps |
| `particle emitter desc` | which kernel features an emitter description bakes |
| `particle motion` | the closed-form particle motion against a numeric reference, sweeps against a test collider, bounds (the scene collision kernel runs only on a GPU: check it in a running editor) |

## Materials

| Suite | Covers |
|-------|--------|
| `material graphs` | graph editing, the JSON format, types and conversions, the generated shader, every shipped example compiled with shaderc |
| `material instances` | a model slot's overrides of its shared material |
| `post process materials` | the entries volumes and cameras hold, how the resolver blends and orders them |
| `material texture use` | which texture nodes of a graph the surface shows as colors, the ones whose Color Space should be sRGB |
| `dynamic geometry` | the geometry Lines and Trails build, trail history, each component's save and load |

## Terrain and foliage

| Suite | Covers |
|-------|--------|
| `terrain` | the layout, the bake and its seams, height queries, the collision cook, the quadtree selection |
| `foliage` | the instance store and its file, edits cell by cell, per-plant LOD and fade, the view and shadow selections, thinning |

## Assets, files and packs

| Suite | Covers |
|-------|--------|
| `asset handle` | `engine/engine/assets/asset_handle.h` |
| `asset load` | prepared loads (`asset_loader::prepare`) and scene commits; run it with `--single-threaded` too |
| `asset writer` | atomic writes through a temp file and the sweep of stale temp files |
| `asset packs` | pack write, mount, read, patches, damaged packs, entries read in pieces |
| `asset references` | the reference scan a deploy walks scenes with |
| `generated assets` | files an import writes beside its source (a model's default materials) |
| `compile gate` | compiles of one compiled file never run together; a request during a compile makes it run again |
| `compile failures` | the record of failed compiles the Content Browser and the editor's tools read |
| `compiled documents` | scenes and prefabs compiled to binary documents, once per change; UI documents that are empty or cannot be read |
| `script source types` | `editor/core/asset_compiler/script_source_types.h`: the types a script file declares, renamed for a copy of it |
| `audio clip encoding` | compiled clips keep the source codec; the deploy's asset index filter |
| `video clip import` | the MP4 / MOV reader on files built in memory, the compiled clip and its data file, a browser build's clip |
| `video playback` | a video stream's clock and the batches it hands the decoder, why a device cannot play a clip, the Video Player's settings (no decoding here: check pictures in a running editor and a web build) |
| `mesh import heuristics` | the importer's deductions on synthetic Assimp data, the search for a model's textures by file name, the list of those it did not find |
| `vertex attributes` | the mesh vertex's colour and second UV set: layout, import defaults, the recorded channels, shapes |
| `normal map green` | a normal map's green direction from its texels, its file name and its model, the Normal Y setting; `UNRAVEL_NORMAL_MAP_CORPUS=<list>` reads a list of maps |
| `morph targets` | morph target data, the CPU deform against a reference, glTF import, model weights and their prefab merge |
| `morph deform` | the morph deform pass's streams over frames on the Noop renderer (CPU path), the models it looks at, and the pages their streams lie in |
| `morph deform plan` | the tables of the dispatches models share (`morph_deform_plan`), followed on the CPU and held against the CPU deform, and the sizes the shaders share with C++ |
| `model frame update` | which models get armatures and default materials in a frame, and the nodes a mesh change leaves |
| `mesh import corpus digest` | imports the models `UNRAVEL_MESH_IMPORT_CORPUS=<list>` names; SKIP without it |
| `fs protocols` | path protocols, long paths, `fs::file_ostream` |
| `fs mirror` | `fs::mirror_directory`, `copy_file_if_changed`, shared reads during a replace |
| `fs syncer` | `fs::syncer` mapping of the meta and compiled trees |
| `fs watcher` | created / modified / removed / renamed reporting, pause, filters |
| `system trash` | files and folders moved to the system's trash; the move itself runs on Linux only, into a home of its own |
| `user protocols` | the `user:` and `cache:` protocols |
| `saves` | the files a player keeps: preferences, save slots, the atomic writer and its queue |

## Deploy, settings and editor libraries

| Suite | Covers |
|-------|--------|
| `deploy library` | `editor/core/deploy/`: content selection, packing, stamps, web and Android builds |
| `assembly references` | `editor/core/deploy/assembly_references.cpp`: the .NET assembly reader and framework trim |
| `binary dependencies` | `editor/core/binary_dependencies/`: the PE import reader, the walk to the libraries beside a player, ldd's listing |
| `settings profiles` | profiles, sparse overrides, texture, audio and foliage variant cooks, cooked web shaders |
| `project audit` | `editor/core/audit/`: the rules, their thresholds and ignores, saved reports |
| `content packages` | `.unravelpkg` export, import, update, removal |
| `script editor` | `editor/core/script_editor/`: the command a script opens with |
| `update check` | `editor/core/update_check/` and `editor/core/https/`; `--network` adds the live checks |
| `sample catalog` | `editor/core/sample_catalog/`: samples.json, the shipped copy, cache, schedule, copies of samples and their versions, unpacking a downloaded sample; `--network` adds the live checks |
| `zip archive` | `editor/core/archive/`: extracting ZIP archives, hostile and damaged ones included |
| `third party notices` | the notices compiled into the engine (`THIRD_PARTY_NOTICES.txt`) |
| `engine version` | `engine/core/version/version.h`: parse and compare by commits since the tag |
| `command line` | `engine/core/cmd_line/parser.h`: `--help` in place of a start, values, invalid and unknown arguments; the same on the runner itself |
| `processes` | `engine/core/process/`: the running executable and its id, Windows command lines, programs whose output is read, failed starts, detached starts |
| `boot config peek` | the cold-boot settings read from a project's settings before systems start |
| `display options` | the player's window mode, size, display, vsync and frame cap |
| `resolution presets` | the editor views' resolution presets |
| `permission requests` | `engine/engine/permissions/permission_requests.h` |

## ECS, scenes and math

| Suite | Covers |
|-------|--------|
| `ecs serialization / prefabs / cloning` | save and load, prefabs, overrides, cloning, binary documents |
| `ecs serialization / binary documents` | the same cases with every prefab and scene asset compiled to a binary document, as a shipped game loads them |
| `binary archive` | packed lists and vectors in compiled documents, floats in JSON, converted JSON, refused and damaged files, reading a document's start alone |
| `scene groups` | additive loads, group unloads, persistent roots |
| `scene change recorder` | the record a script command's undo step is made from: undo and redo give byte-equal scene saves; it saves only what it touches |
| `transform math` | `math::transform_t` and the rotation helpers |
| `transform parity` | `math::transform_t` against `math::transform_legacy_t` and double references, far from the origin included |
| `crash log` | `engine/core/crash/`: what `CrashLog.txt` says after an exception that nothing catches, on a bare thread, on a `std::thread` and from a noexcept function, and after a fault; each crash is a runner of its own |
| `curve` | `math::curve` and `math::gradient` |

## Physics, animation, audio

| Suite | Covers |
|-------|--------|
| `shape fit` | the collider a new body gets from its model's mesh, why a body collides with nothing |
| `physics contacts / destroy funnel` | contact events, the entity destroy funnel |
| `box3d backend smoke` | the Box3D backend on the real scene |
| `box3d joints and ragdolls` | joints, ragdolls and their body properties |
| `destruction fracture` | the tool that cuts a destructible's pieces when its asset compiles |
| `destruction runtime` | destructibles while a scene plays: damage, islands and their Box3D bodies |
| `animation` | the animation player, pose blending, blend spaces |
| `baked animation` | baked animation stores and instanced draws with states |
| `ik solvers` | IK solver correctness |
| `audio voice pool` | the voice pool that owns every playing source |

## Navigation

| Suite | Covers |
|-------|--------|
| `navigation build` | a tile's sources, the tile builder and its voxel cache, the build scheduler, the .nav file |
| `navigation format` | a .nav file's tiles have the layout the browser's 32-bit player reads |
| `navigation query` | paths, partial paths and their reasons, islands, raycasts, area costs, cost overlays |
| `navigation links` | Nav Links and Generate Links, agents crossing them |
| `navigation runtime` | Nav Obstacles, Runtime Updates Geometry, Bake In Game |
| `navigation crowd` | Nav Agents and script groups walking the mesh, the same on one thread and many |
| `navigation bench` | tile build, path and streaming timings; SKIP without `--bench` |

## Input and UI

| Suite | Covers |
|-------|--------|
| `input states` | key and button states between frames, positions in scaled windows |
| `input touch` | touches frame by frame (`Input.GetTouch`) |
| `input cursor` | the cursor lock and visibility hold |
| `input virtual controls` | the virtual gamepad and pointer zones, dead zones, opposing keys and bindings read together |
| `ui document order` | draw and input order of screen-space documents |
| `ui system lifecycle` | the UI system outside its initialised lifetime |

## Scripting

| Suite | Covers |
|-------|--------|
| `script bindings` | every C# internal call under `engine_data/data/scripts` is registered by `register_script_bindings` under the name the weaver binds (`Namespace.Type::method`); the scan that reads the declarations |
| `dotnet install help` | what a start says when it finds no .NET it can run, and the steps it gives |

## Threading and profiler

| Suite | Covers |
|-------|--------|
| `threading mode` | the single-threaded mode and its frame clock |
| `parallel pools` | the engine's two parallel pools (`engine/core/concurrency/parallel.h`) |
| `thread cpu time` | scope CPU time never exceeds wall time; sleeps are not busy |
| `profiler threads` | the profiler's per-thread event rings, spans of scripts, script memory per frame, the summary of frames |

## Agent docs

`agent docs` checks that every backticked repository path and relative link in `AGENTS.md`
files and `.agents/` exists, that nothing names a file under the tasks folder, that the text and
the skills' scripts are ASCII, and each skill's frontmatter (its folder's name, a description of
at most 1024 characters, no `paths` key) and length (SKILL.md at most 500 lines).

## Visual tests

Scripts in `tests/visual/` render scenes in an editor of their own and compare captures. They are
no suites of the runner and run by hand (Python 3, standard library). Build `editor` and
`engine_data` of the tree first, and run nothing else from that `bin` meanwhile: editors started
from one `bin` share its shader cache. Exit code 0 when every check passes, 1 when one fails, 2
when the test could not run; `report.txt` and image sheets are in
`<bin>/test_results/visual/<test>/`. `tests/visual/visual_check.py` holds what scripts share.

| Script | Covers |
|--------|--------|
| `editor_start.py` | an editor starts, opens a new project, draws the default scene preset and logs no error; on macOS also that its programs load no library another Mac lacks. `--bin` takes any runtime folder; `macos.yml` runs it |
| `transform_skew.py` | meshes under skewed, sheared and mirrored transforms against twins with the transform baked into their vertices: normals, the lit image without GI and with it |

```bash
python tests/visual/transform_skew.py --config RelWithDebInfo --port 27419
```

## Adding a suite

- One file in `tests/tests/suites/` with `REGISTER_TEST_SUITE("name", run_function)`, or
  `REGISTER_TEST_SUITE("name", run_function, {.lane = ::unravel::suite_lane::tools})` for a lane;
  the function takes `rtti::context&` and returns nothing. Re-configure: the sources are globbed.
- The file says `using namespace unravel::test;` after its includes, outside every `#if` (one
  inside an `#ifdef _WIN32` include block compiles here and fails on Linux and macOS), and calls
  each case as `RUN_CASE(test_round_trip(temp));`: the case is timed, named in reports, filtered
  by `--case`, and an exception it throws fails it without ending the suite.
- A Windows build compiles none of a suite's `#else` / `#ifndef _WIN32` branches. After an edit
  that reaches them, or an edit made by a script over many suites, the Linux CI job run
  with `run_tests` is the check.
- Suites do not initialise threadpp or the asset manager: the runner already owns them.
- Nothing the suite does may outlive the process state it changed: a protocol it adds, the
  single-threaded switch, bgfx started on the Noop renderer. Each suite has a process of its own
  in a parallel run, but `--jobs 1` runs them all in one.
- A test of a first-party library's behaviour goes in that library's suite (`deps/AGENTS.md`).

## Writing checks

`tests/tests/harness.h` documents every function (`check_near`, `check_eq`, `skip`, `use_tool`,
`run_tool`, `run_parallel_map`). Rules:

- No per-file counters; a file's own helper for its types calls `check()`. `require()` is for what
  the rest of the case needs.
- A known defect is a `check_xfail` with its reason; once it holds it reports XPASS and becomes a
  `check()`.
- Waits are bounded: `wait_until`, or a spin with a deadline that fails a check. The deadline only ends a
  hung wait, so it is many times what the step needs. Programs run
  through `run_tool`, never `std::system`.
- A check gives the same result on every run and every machine. It never compares how long something took,
  or two such times: whatever else the machine runs changes the answer. Check the work instead (what was
  read, how many entries were saved, that the data is the same). A time worth knowing is printed, not checked.
- Temporary files go to `temp_path(name)`, never a fixed name under the temp folder.
- Independent slow steps (compiles) run in `run_parallel`; check the results after, in order.
  `note_progress()` keeps the watchdog quiet through a long step without checks.
