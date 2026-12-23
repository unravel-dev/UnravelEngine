# unravel-tests suites

Every engine validation suite runs in one runner, `unravel-tests` (target `tests`, sources in
`tests/tests/`). A first-party library's own suite is in [dependencies.md](dependencies.md);
the browser page's Node tests are in [players-and-ci.md](players-and-ci.md).

## Contents

- Running
- Parallel runs
- Slow suites
- Rendering and shaders
- Materials
- Assets, files and packs
- Deploy, settings and editor libraries
- ECS, scenes and math
- Physics, animation, audio
- Input and UI
- Scripting
- Threading and profiler
- Agent docs
- Visual tests
- Adding a suite
- Writing checks
- CTest

## Running

```bash
cmake --build build/<Config> --target tests
build/<Config>/bin/unravel-tests                        # every suite, in parallel workers
build/<Config>/bin/unravel-tests --suite "fs mirror"    # suites whose name contains the text
build/<Config>/bin/unravel-tests --jobs 1               # every suite in this process, one after another
```

| Option | Effect |
|--------|--------|
| `--suite`, `-s` | run only suites whose name contains the text |
| `--case` | run only the cases whose name contains the text (`test_round_trip`) |
| `--jobs`, `-j` | worker processes at once; 0 (default) one per two cores; 1 runs in this process |
| `--list` | print every suite with its lane, idle timeout and folder name, then exit (no engine boot) |
| `--strict` | a missing tool or an expected failure that passes fails the suite (CI) |
| `--no-tools` | skip the checks that run shaderc or texturec (the graph and shader checks in seconds) |
| `--idle-timeout` | seconds without progress before a suite is stopped; -1 (default) the suite's own, 0 never |
| `--junit` | write the results to a file as JUnit XML, a testcase per case |
| `--repeat` | run the selection this many times (flaky checks) |
| `--shuffle` | in-process order shuffled with this seed (order dependence) |
| `--verbose` | print every suite's output in a parallel run, not only a failing one's |
| `--worker` | run one suite, named exactly, as a worker (what the parallel run and CTest start) |
| `--bench`, `-b` | benchmarks as well as checks (`ecs serialization` timings, `fs watcher` latency, `mesh shapes` compiles every shape) |
| `--bench-only` | benchmarks, no checks |
| `--network` | also the checks that reach the internet (`update check`, `sample catalog`) |
| `--single-threaded` | engine option: every job, parallel loop and frame runs on the main thread, as in the browser (`engine/core/concurrency/threading_mode.h`) |

- One suite, or `--jobs 1`, runs in this process and prints as it goes, as before. More than one
  runs in parallel workers (next section).
- The runner exits with 1 when a suite fails, times out or crashes; its last log line counts them
  ("N failing check(s); M suite(s) did not pass"). Skips and expected failures pass.
- Each suite gets an empty `app:` folder of its own, `<bin>/test_results/<suite>/app`; temp files
  go to `<temp>/unravel-tests/<process id>/`, so a Debug and a RelWithDebInfo run at once share
  nothing.
- `mesh import corpus digest` is opt-in: `UNRAVEL_MESH_IMPORT_CORPUS=<list>` names the models;
  without it the suite reports SKIP.

## Parallel runs

The same executable is the parent and every worker: the parent starts
`unravel-tests --worker "<suite>"` once per suite with the other options it was given, reads the
worker's protocol lines (`@@unravel-tests ...`) and prints one line per finished suite, the whole
output of a suite that did not pass, and a table, slowest first, at the end.

- Lanes (`tests/tests/harness.h`, `suite_traits`): `normal`; `tools` (shaderc or texturec on many
  threads, takes a quarter of the slots); `exclusive` (timing or thread pool checks: run alone,
  one after another, after the rest). `--list` shows each suite's lane.
- The longest suites start first, by the times in `<bin>/test_results/durations.txt`, which every
  parallel run rewrites. A tools suite with no recorded time starts first.
- A worker logs to `<bin>/test_results/<suite>/Log.txt`; its output is kept beside it in
  `output.txt`. The parent itself still logs to `<bin>/Log.txt`.
- Nothing waits forever: a watchdog stops a suite that makes no progress (no case starting or
  ending, no check) for its idle timeout (300 s; 900 s for tools) and prints the case it was in;
  the parent stops a silent worker 120 s after that. A slow suite that keeps checking is never
  stopped. A crash ends only its own worker, reported as CRASH with the exit code and the case.

## Slow suites

These run `shaderc` (or `texturec`) found beside the runner; never beside a build or a busy
editor, and never under a hard timeout. Times are a full parallel run, RelWithDebInfo on a quiet
32-thread machine (about 100 s in all).

- `eshader files` - 60 s: every `.eshader` the engine and editor ship, for every renderer; its
  longest jobs are fxc compiles on `.dxbc` (`cs_gi_probe_trace`, `cs_gi_integrate`,
  `fs_gi_scene_debug`: 11-16 s).
- `fs watcher` - 37 s, sleeps for quiet periods; the exclusive lane runs it alone.
- `material graphs` - 30 s: every example graph and every node, every tested renderer.
- `gi constants / reference oracle` - 14 s beside the others: every GI shader for SM 5.0,
  GLSL 440 and SPIR-V.
- `settings profiles` - 6 s: cooks web shaders and texture variants, step by step.
- The compiles of `eshader files`, `gi constants` and `material graphs` run together
  (`test::run_parallel`) and each prints its slowest jobs: a suite lasts at least as long as its
  slowest single compile. Under `--single-threaded`
  they run one by one and take hours: run the other suites one by one there.

## Rendering and shaders

| Suite | Covers |
|-------|--------|
| `eshader files` | `.eshader` parser and errors, variants, inputs, `gfx::shader::find_variant`, compiled files from packs, every shipped shader on every renderer |
| `render feature shaders` | the feature requirement table against the committed compiled compute shaders |
| `render feature support` | which rendering features a device runs, from its capabilities |
| `feature limits` | project feature limits and render scale (`pipeline::apply_feature_limits`) |
| `render view` | texture descs, `gfx::render_view` texture access, the transient texture pool |
| `camera relative` | world positions rebuilt from depth far from the origin in float, the probe passes' view direction, the camera's eye and last frame's, and screen points in pixels of the camera's own viewport (`world_to_viewport`, `viewport_to_ray`, `viewport_to_world`) |
| `texture mip skip` | a texture made from a parsed image without its top mips: sizes, bytes, zero-copy ranges, the tail level |
| `texture residency` | the eviction planner and registry: drops to mip tails, rises, read kinds, accounting, the frame pass |
| `render change` | render change tracking: what an edit changes, per aspect |
| `render culling / batching` | CPU culling and batching, shadow culling |
| `shadow atlas` | where each light's shadow map sits |
| `shadow caching` | what shadow map caching keys on outside the shadow pass |
| `pre-exposure` | the view pre-exposure's GPU share and uniform layout |
| `fog` | height fog document round trip, volume blending, fog pass parameters, froxel grids |
| `specular occlusion / GTSO table` | the occlusion table against its reference integral |
| `shader constant tables` | no shipped shader indexes a constant table at run time |
| `gi constants / reference oracle` | GI constants in C++ against the shader mirror, the reference tracer, GI shader compiles |
| `gi bake / sdf / clipmap` | surface cache bake, distance fields, clipmap invariants |
| `raytracing backends` | the engine's BVH and Embree (`engine/core/raytracing`) on every backend the build has |
| `world triangles` | the triangles rays are traced through (`engine/engine/rendering/tracing`): a walk of the packed buffers against brute force, the shader's rows and bits, each submesh's LODs, their measured errors and the file they are read from, the LOD chosen for each submesh when a scene does not fit, the pool's size, its ranges and the fewest that move for a gap, and what it holds while wishes change and reads come late or damaged |
| `mesh shapes` | the built-in shapes (`engine_data/data/meshes`, `engine/engine/rendering/mesh_shape.h`), their compile, and how an image lies on them: upright and unmirrored from outside on every face of the cubes and down the round sides |
| `mesh skinning` | baking a skin into mesh load data |
| `skinning palettes` | the CPU side of the skinning palette buffer |
| `instanced draws` | scripted instance draws (`Graphics.DrawMeshInstanced`) |
| `debug draw` | the shapes scripts draw with `Gizmos`: lifetimes (frame, timed, paused, play end), sources, the gizmo hooks' pass, caps, a disabled list storing nothing |
| `particle emitter desc` | which kernel features an emitter description bakes |
| `particle motion` | the closed-form particle motion against a numeric reference; sweeps against a test collider (contact time, cast limit, rest, stick); the scene collision kernel's layout against C++ (the kernel itself runs only on a GPU: check it in a running editor) |

## Materials

| Suite | Covers |
|-------|--------|
| `material graphs` | graph editing, the JSON format, types and conversions, the generated shader, every shipped example compiled with shaderc |
| `material instances` | a model slot's overrides of its shared material |
| `dynamic geometry` | the geometry Lines and Trails build: vertex packing, the strip builder's shapes, corners, caps and UV modes, trail history, each component's save and load |

## Assets, files and packs

| Suite | Covers |
|-------|--------|
| `asset handle` | `engine/engine/assets/asset_handle.h` |
| `asset writer` | atomic writes through a temp file and the sweep of stale temp files |
| `asset packs` | pack write, mount, read, patches, damaged packs, entries stored raw and read in pieces (`readable_file`), the compression wrapper |
| `asset references` | the reference scan a deploy walks scenes with |
| `generated assets` | files an import writes beside its source (a model's default materials) |
| `compile gate` | compiles of one compiled file never run together; a request during a compile makes it run again |
| `audio clip encoding` | compiled clips keep the source codec; the deploy's asset index filter |
| `video clip import` | the MP4 / MOV reader (l-smash) on files built in memory: codecs, sample tables, fragments, edit lists, refusals, reads from several threads at once; the compiled clip and its data file beside it; a browser build's clip (the source file whole as its data) and the deploy's Cooking Video step |
| `video playback` | a video stream's clock and the batches it hands bgfx's decoder, which updates may change its picture (so the copy into a Target runs only then), the decoder frame they are written into, the clip's data read from its data file (missing, the wrong size, replaced while read), why a device cannot play a clip, a browser clip's checks and the type its video element is asked about, a video following its sound, the Video Player's settings, play requests and Audio Source; no decoding (the runner has no GPU or browser: check pictures in a running editor and a web build) |
| `mesh import heuristics` | the importer's deductions on synthetic Assimp data |
| `vertex attributes` | the mesh vertex's colour and second UV set: layout, import defaults, the recorded channels, shapes |
| `normal map green` | a normal map's green direction from its texels and its file name, the Normal Y setting, the model import that records Up or Down for a map its UVs read differently or that takes the direction the model's maps agree on, and the bitangent every mesh needs for green to read as up (a file's own tangents, computed ones, the built-in shapes); `UNRAVEL_NORMAL_MAP_CORPUS=<list>` reads a list of maps (opt-in) |
| `morph targets` | morph target data (merging by name, thresholds, skin-split copies, binary round trip), the CPU deform against a float reference, glTF import of a closed mouth (welding keeps the lips apart, names, default weights, curves; Import Morph Targets off), model weights and their by-name prefab merge |
| `morph deform` | the morph deform pass's streams over frames on the Noop renderer (CPU path): a new shape, a still model, a weight change, a model no view used kept as it was, one entering a camera's view deformed with no motion |
| `mesh import corpus digest` | imports a model corpus (opt-in) |
| `fs protocols` | `fs::add_path_protocol`, `resolve_protocol`, `convert_to_protocol`, long paths, `fs::file_ostream` writing every byte |
| `fs mirror` | `fs::mirror_directory` (with a source replaced, as a deploy ships a cooked variant), `copy_file_if_changed`, shared reads during a replace |
| `fs syncer` | `fs::syncer` mapping of the meta and compiled trees |
| `fs watcher` | created / modified / removed / renamed reporting, pause, filters (`--bench` about 50 s) |
| `user protocols` | the `user:` and `cache:` protocols |

## Deploy, settings and editor libraries

| Suite | Covers |
|-------|--------|
| `deploy library` | `editor/core/deploy/`: content selection, packing, stamps, web and Android builds |
| `assembly references` | `editor/core/deploy/assembly_references.cpp`: the .NET assembly reader and framework trim |
| `binary dependencies` | `editor/core/binary_dependencies/`: the PE import reader, the walk to the libraries beside a player, ldd's listing |
| `settings profiles` | profiles, sparse overrides, texture, audio and foliage variant cooks, cooked web shaders |
| `content packages` | `.unravelpkg` export, import, update, removal |
| `update check` | `editor/core/update_check/` and `editor/core/https/`; `--network` adds the live checks |
| `sample catalog` | `editor/core/sample_catalog/`: samples.json, which list wins, the shipped copy and its pictures, cache, schedule, copies of samples among projects and their versions; `--network` adds the live checks |
| `third party notices` | the notices compiled into the engine (`THIRD_PARTY_NOTICES.txt`) |
| `engine version` | `engine/core/version/version.h`: parse and compare by commits since the tag |
| `boot config peek` | the cold-boot settings read from a project's settings before systems start |
| `display options` | the player's window mode, size, display, vsync and frame cap |
| `resolution presets` | the editor views' resolution presets |
| `permission requests` | `engine/engine/permissions/permission_requests.h` |

## ECS, scenes and math

| Suite | Covers |
|-------|--------|
| `ecs serialization / prefabs / cloning` | save and load, prefabs, overrides, cloning, binary documents (`--bench` adds timings for JSON and binary documents) |
| `ecs serialization / binary documents` | the same cases with every prefab and scene asset compiled to a binary document, as a shipped game loads them |
| `binary archive` | packed lists in compiled meshes and clips, packed vectors (JSON unchanged, per-component overrides), converted documents, refused rows (either way, the list kept), rows of nothing refused at save, names ending with the rows, broken compiled files, the zero preamble, reading a document's start alone, forward-only streams, member key listing |
| `scene groups` | additive loads, group unloads, persistent roots |
| `scene change recorder` | the record a script command's undo step is made from: undo and redo give byte-equal scene saves for changed values, added and removed components, made and destroyed subtrees, reparents and reorders; the whole-scene check; the cost of 10 entities in a scene of 100000 against one of 100 |
| `transform math` | `math::transform_t` and the rotation helpers |
| `transform parity` | `math::transform_t` against `math::transform_legacy_t` and double references: random edit sequences, matrices in, positions far from the origin, double positions (`--bench` adds timings) |
| `curve` | `math::curve` and `math::gradient` |

## Physics, animation, audio

| Suite | Covers |
|-------|--------|
| `physics contacts / destroy funnel` | contact events, the entity destroy funnel |
| `box3d backend smoke` | the Box3D backend on the real scene |
| `bullet task scheduler` | the threads Bullet's step runs on: whole loops, equal sums, workers that wake up |
| `box3d joints and ragdolls` | joints, ragdolls and their body properties |
| `animation` | the animation player, pose blending, blend spaces |
| `baked animation` | baked animation stores and instanced draws with states |
| `ik solvers` | IK solver correctness |
| `audio voice pool` | the voice pool that owns every playing source |

## Input and UI

| Suite | Covers |
|-------|--------|
| `input states` | key and button states between frames, positions in scaled windows |
| `input touch` | touches frame by frame (`Input.GetTouch`) |
| `input cursor` | the cursor lock and visibility hold |
| `input virtual controls` | the virtual gamepad and pointer zones |
| `ui document order` | draw and input order of screen-space documents |
| `ui system lifecycle` | the UI system outside its initialised lifetime |

## Scripting

| Suite | Covers |
|-------|--------|
| `script bindings` | every C# internal call under `engine_data/data/scripts` is registered by `register_script_bindings` under the name the weaver binds (`Namespace.Type::method`); the scan that reads the declarations |

## Threading and profiler

| Suite | Covers |
|-------|--------|
| `threading mode` | the single-threaded mode and its frame clock |
| `parallel pools` | the engine's two parallel pools (`engine/core/concurrency/parallel.h`) |
| `thread cpu time` | scope CPU time never exceeds wall time; sleeps are not busy |
| `profiler threads` | the profiler's per-thread event rings |

## Agent docs

`agent docs` checks that every backticked repository path and relative link in `AGENTS.md`
files and `.agents/` exists, that nothing names a file under the tasks folder, that the text
is ASCII, and that each skill's frontmatter names its folder.

## Visual tests

Scripts in `tests/visual/` render scenes in an editor and compare captures. They are not suites
of the runner and run by hand (Python 3, standard library). Each starts an editor of its own on
`--port` (never another session's) with a fresh project in its output folder,
`<bin>/test_results/visual/<test>/`, builds its scene over MCP and writes `report.txt` and image
sheets there. Build `editor` and `engine_data` of the tree first, and run nothing else from that
`bin` meanwhile: editors started from one `bin` share its shader cache. Exit code 0 when every
check passes, 1 when one fails, 2 when the test could not run.

| Script | Covers |
|--------|--------|
| `transform_skew.py` | meshes under skewed, sheared and mirrored transforms (mirrored ones also see-through and skinned) against twins with the whole transform baked into their vertices and normals, in the G-buffer normals, the lit image without GI and the lit image with GI; a rigid case sets the floor and a control case with a small skew error must fail |

```bash
python tests/visual/transform_skew.py --config RelWithDebInfo --port 27419
```

`tests/visual/visual_check.py` holds what the scripts share: the editor session, MCP calls, PNG
files and image comparison.

## Adding a suite

- One file in `tests/tests/suites/` with `REGISTER_TEST_SUITE("name", run_function)`, or
  `REGISTER_TEST_SUITE("name", run_function, {.lane = ::unravel::suite_lane::tools})` for a lane;
  the function takes `rtti::context&` and returns nothing. Re-configure: the sources are globbed.
- The file says `using namespace unravel::test;` after its includes, outside every `#if` (one
  inside an `#ifdef _WIN32` include block compiles here and fails on Linux and macOS), and calls
  each case as `RUN_CASE(test_round_trip(temp));`: the case is timed, named in reports, filtered
  by `--case`, and an exception it throws fails it without ending the suite.
- A Windows build compiles none of a suite's `#else` / `#ifndef _WIN32` branches. After an edit
  that reaches them, or an edit made by a script over many suites, the Linux CI job is the check.
- Suites do not initialise threadpp or the asset manager: the runner already owns them.
- Nothing the suite does may outlive the process state it changed: a protocol it adds, the
  single-threaded switch, bgfx started on the Noop renderer. Each suite has a process of its own
  in a parallel run, but `--jobs 1` runs them all in one.
- A test of a first-party library's behaviour goes in that library's suite (`deps/AGENTS.md`).

## Writing checks

Everything is in `tests/tests/harness.h`; there are no per-file counters.

- `check(condition, what)`; `check_near(actual, expected, tolerance, what)` and `check_eq(...)`
  print both values on failure. A file's own helper for its types calls `check()`.
- `require(condition, what)` ends the case when it fails: for what the rest needs.
- `check_xfail(condition, what, reason)` marks a known defect: XFAIL while it fails, XPASS (a
  failure under `--strict`) once it holds, so it can become a `check()`.
- `skip(reason)` ends the case as skipped; `skipped(reason)` records a part that did not run and
  goes on. `use_tool("shaderc")` / `require_tool("texturec")` skip when the tool is not built
  beside the runner or `--no-tools` is given.
- Waits are bounded: `wait_until(is_done, timeout, what)`, or a spin with a deadline that fails a
  check. `run_tool(arguments, timeout)` runs a program, never `std::system`.
- `temp_path(name)` is the place for temporary files, never a fixed name under the temp folder.
- `run_parallel` / `run_parallel_map` run independent slow steps (compiles) at once; check the
  results after, in order, so the report reads the same every run. `note_progress()` keeps the
  watchdog quiet through a long step without checks.

## CTest

Not wired in; the runner is built so that it can be. A CTest discovery script would read
`unravel-tests --list` (name, lane, idle timeout, folder name, tab separated) and add one test
per suite running `unravel-tests --worker "<name>"`: lane `exclusive` -> `RUN_SERIAL`, `tools` ->
`PROCESSORS`, the idle timeout -> `TIMEOUT`, `SKIP_RETURN_CODE 77`. A worker exits with 0 (pass),
1 (fail), 3 (watchdog timeout) or 77 (skipped).
