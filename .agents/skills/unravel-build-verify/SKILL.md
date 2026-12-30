---
name: unravel-build-verify
description: >-
  Builds and verifies UnravelEngine: the configured CMake trees, engine_data and
  editor_data, the unravel-tests runner and its suites, the web and Android player
  templates, first-party library suites, bgfx pin moves and patches, the GitHub workflows
  and packages. Use after a code or data change, before calling work done, or for a
  configure, compile, link, test or CI failure.
---

# Build and verify

Building the configured trees, the data targets, the test runner, the player templates, the
first-party library suites and the GitHub workflows. Owns `CMakeLists.txt`,
`CMakePresets.json`, `cmake/`, `.github/` and `tests/`. AGENTS.md ("Build and test") holds the
tree, target and job-count rules; this skill holds the detail behind them. Shader compile
checks belong to `unravel-rendering`, editor smoke checks over MCP to `unravel-editor-mcp`,
measurements and A/B runs to `unravel-debugging`.

## Gotchas

Trees and targets

- `--target editor` (or `game`, `tests`) copies no data. The data targets and the player templates
  are in the default build: a plain `cmake --build build/<Config>` builds them.
- After an engine change build `game` before a desktop deploy: `--target editor` does not rebuild
  `<bin>/unravel-player`, and the deploy compares only its version stamp, so a player older than
  uncommitted changes ships unnoticed.
- `engine_data` copies the whole `engine_data/` folder, the committed `engine_data/compiled/`
  included, over `<bin>/data/engine/`, replacing local compiles there. Built while an editor
  runs from that bin, it makes the editor recompile every asset and can leave it broken (no
  Scene panel camera): stop that editor first, or copy only the changed file.
- `engine_data` copies bgfx's `bgfx_shader.sh` and `bgfx_compute.sh` into
  `engine_data/data/shaders/` in the source tree on every build; edits to those two files
  vanish.
- Undefined symbols for every member of a new class mean the tree was not re-configured after
  adding the file; that failed link also removes the old executable from `<bin>`.
- Unity batches (`UNITY_BUILD_UNIQUE_ID ANONYMOUS`) merge the anonymous namespaces of their files,
  and an added file shifts every later batch, so old pairs can meet. A wrapper namespace plus
  `using namespace` does not isolate names; give file-local names a feature-specific spelling or
  keep them in the feature's header. `engine/core/graphics`, `engine/core/math`,
  `engine/core/seq`, `engine/core/serialization`, `threadpp`, `ospp` and `clrpp` are unity builds
  in every configuration, Debug included.
- Windows trees build with clang++ in GNU-driver mode against the Microsoft STL (the release
  preset `windows-x64-clang-msvc-gnu` does the same): CMake's `MSVC` is false there. Test the
  capability (`check_cxx_source_compiles`) instead of `if(MSVC)`.
- With clang and the Microsoft STL, `std::find`, `count`, `remove` or `replace` on a type with a
  defaulted `operator==` whose size is not 1, 2, 4 or 8 bytes fails the `static_assert`
  "unexpected size" in `_Find_vectorized`; use the `_if` form with a lambda.
- The desktop and Android player templates are built in the editor's configuration; the web
  player sub-build is always Release. Do not pin another configuration for speed; state the
  cost and let the user choose.
- A shaderc run that fails with no error text crashed: run `<bin>/shaderc` on that file and
  read the exit code (0xC00000FD is a stack overflow; shaderc links with the 8 MB reserve of
  `unravel_set_default_thread_stack` in `CMakeLists.txt`).
- An out-of-memory build: look at what else was running before lowering the job count, and
  ask first. The player sub-builds have their own job counts (`UNRAVEL_WEB_PLAYER_JOBS`,
  `UNRAVEL_ANDROID_PLAYER_JOBS`).

Running and testing

- Wait for the build's end and confirm the link line and the executable's time stamp before any run
  that depends on the change. A build chained into a background run hides its failure, and the run
  measures the old binary.
- A suite that hits an assert in the Debug runner puts an assert dialog on the screen and is reported as
  `CRASH ... exit code -2147483645 (0x80000003)`. Keep the runner's whole output in a file and read its summary
  lines ("N suites: ... crashed", "N checks, ..."): with more than one suite a result line starts with `[ n/m]`,
  so a filter for lines that start with PASS or FAIL hides a crash.
- A runner whose own CPU time stays flat while `shaderc` children run is working, not hung.
- A test that needs an amount of time to pass waits on the clock that is read (loop on `steady_clock::now()`
  with short sleeps); one `sleep_for` can end early by part of a timer tick (15.6 ms on
  Windows).
- Shipped editors are always Release; Debug and RelWithDebInfo trees exist only to develop
  the engine. Deploy and store safeguards cover what users of a shipped editor can reach, not
  states only engine developers are in.

CI and tools

- Run a workflow only when the user asks (runner minutes). Fix what a run does, never when it runs:
  the commented `#on: [push, pull_request]` line records that choice. When a subagent touched a
  workflow, diff its `on:` block against HEAD.
- A CI pin or a comment is no proof of a tool limit: run that tool version before writing a limit
  into docs, or call it unverified.
- Version safety checks stay strict during A/B and bisect work; ask before relaxing one to
  stop its prompts.
- Editing files from Git Bash (line endings, backslashes), background jobs and stopping processes:
  read [shell.md](shell.md) before the first scripted edit.

## How it works

- Targets: `deps` -> `engine` (static) -> `editor` (`unravel-editor`), `game`
  (`unravel-player`; `main` on Android) and `tests` (`unravel-tests`, which also links the
  `editor/core` libraries). The player templates build after the editor while
  `UNRAVEL_PLAYERS_AFTER_EDITOR` is on.
- The runtime folder is `<tree>/bin` (`<tree>/bin/<Config>` with a multi-config generator):
  the executables, `shaderc` / `texturec` / `geometryc`, `data/engine`, `data/editor`,
  `clrpp/`, `players/web`, `players/android-arm64`, `Log.txt` (rewritten at each start) and
  `CrashLog.txt` / `CrashLog.dmp`.
- The runner boots the engine as a service (`tests/tests/tests.cpp`) with threading and the
  asset manager only: no window, renderer, audio, scripting or ECS systems; a suite that needs
  a renderer starts bgfx's Noop one. Shader and data suites read the source tree through the compile
  definitions of `tests/tests/CMakeLists.txt`, not the copies in `<bin>/data`.
- bgfx is fetched with FetchContent at the pin of the bgfx.cmake fork and patched at every
  configure ([dependencies.md](dependencies.md)).

## Procedures

Build and check a change: re-configure when a source file was added or removed, build the touched
targets with their data targets, build `build/RelWithDebInfo` too for new engine, editor or game
files, run the area's suites, and launch from the runtime folder (it is also the working directory).

Reference files:

- [test-suites.md](test-suites.md) - to pick a suite, run or add one: options, every suite with what
  it covers, the visual tests in `tests/visual/`
- [players-and-ci.md](players-and-ci.md) - when a player template, the browser page's scripts, a
  workflow, a sample or a release package is involved
- [dependencies.md](dependencies.md) - before changing a first-party library, moving the bgfx pin or
  patching bgfx
- [shell.md](shell.md) - before a scripted edit or a long background job in Git Bash

## Verify

| Changed | Build | Check |
|---------|-------|-------|
| engine code | `engine` and its users (`editor`, `game`, `tests`) | the area's suites |
| `math::transform`, or how draws take a world matrix | `editor`, `engine_data` | `python tests/visual/transform_skew.py` |
| editor code | `editor`; `tests` when `editor/core/` changed | the area's suites, a clean editor start |
| a new `.cpp` or `.h` | re-configure, then RelWithDebInfo as well | the unity batches compile |
| `engine_data/`, `editor_data/` | `engine_data` / `editor_data` | the editor imports them without errors |
| `game/web/wwwroot/` scripts | none | `node --test game/web/tests/*.mjs` |
| CMake files | re-configure both trees | `cmake -DRUNTIME_DIR=build/<Config>/bin -P cmake/check_package.cmake` |
| a first-party library | the library alone ([dependencies.md](dependencies.md)) | its `<lib>_test` |
| skills, `AGENTS.md` | `tests` | `unravel-tests --suite "agent docs"` |

A clean editor start: `<bin>/Log.txt` holds no `[error]` or `[critical]` line; how to start
and stop an editor and read its log is in `unravel-editor-mcp`.

## Entry points

| File | What it holds |
|------|---------------|
| `CMakeLists.txt` | options, data targets, shaderc stack, install layout |
| `engine/engine/CMakeLists.txt`, `editor/editor/CMakeLists.txt` | source globs, unity settings |
| `tests/tests/tests.cpp`, `tests/tests/tests.h` | runner boot, options, the three run modes |
| `tests/tests/harness.h` | what suites check with, suite registration and lanes |
| `tests/tests/runner.h` | results, the watchdog, worker protocol, scheduler and report |
| `tests/tests/CMakeLists.txt` | runner libraries, source-tree paths |
| `cmake/web_player.cmake`, `cmake/android_player.cmake` | player sub-builds and their options |
| `cmake/check_package.cmake` | what a runtime folder or a package must hold |
| `deps/3rdparty/bgfx/CMakeLists.txt` | bgfx pin, patch step, build options |
| `.github/workflows/release.yml` | release packages, Linux images and compilers |
