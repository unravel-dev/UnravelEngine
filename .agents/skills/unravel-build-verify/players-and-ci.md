# Player templates, browser page tests, workflows and packages

## Player templates

The editor's deploys copy a player template from `<bin>/players/` (desktop: the
`unravel-player` beside the editor). Each template carries a stamp with the engine version;
a deploy refuses a player whose version differs from the editor's (`editor/core/deploy/files.h`),
so rebuild the templates after a commit.

Two sub-builds make the web and Android templates; the header comments of `cmake/web_player.cmake`
and `cmake/android_player.cmake` list their options and tools. Both:

- configure again after every host configure, so files added since reach them;
- wait for the `editor` target while `UNRAVEL_PLAYERS_AFTER_EDITOR` is on (the default);
  `-DUNRAVEL_PLAYERS_AFTER_EDITOR=OFF` builds one without the editor, as the release
  workflow's shared players do;
- take `AUTO` (build when the tools are found, else say why not), `ON` (fail the configure
  when a tool is missing) or `OFF`.

| Target | Option | Sub-build | Writes |
|--------|--------|-----------|--------|
| `web_player` | `UNRAVEL_WEB_PLAYER` | `<tree>/web`, always Release; the Emscripten of a .NET SDK with the wasm-tools workload (`install_web_tools.ps1` / `.sh`), and `clrpp_managed` | `<bin>/players/web` |
| `android_player` | `UNRAVEL_ANDROID_PLAYER` | `<tree>/android-arm64`, in the host tree's `CMAKE_BUILD_TYPE` (a Debug player is large and slow, the user's trade to make); the NDK (`install_android_studio.ps1` / `.sh`) | `<bin>/players/android-arm64` |

## Browser page tests

The page's own scripts (`game/web/wwwroot/`) have Node tests that need no build:

```bash
node --test game/web/tests/*.mjs
```

Run them after changing `data.js`, `graphics.js`, `audio.js` or what `main.js` takes from them.

## Workflows

All six in `.github/workflows/`. The first three turn the player templates off and build the test
runner; they run every suite with `--strict` only when the run ticks `run_tests`, which is off by default.

| Workflow | What a run does |
|----------|-----------------|
| `windows.yml` | MSVC 2022 and clang GNU-driver legs |
| `linux.yml` | Ubuntu 22.04 and 24.04, GCC and clang legs |
| `macos.yml` | Apple silicon runners; with `start_editor` ticked it also starts the editor on the runner's Metal device (`tests/visual/editor_start.py`) and keeps pictures and logs as the artifact `editor-start-<os>` |
| `release.yml` | editor packages for Windows and Ubuntu 20.04 to 26.04, uploaded to a GitHub release with `latest.json` and `samples.json`; then `docs.yml` |
| `docs.yml` | the two documentation sites (`docs/README.md`), published to GitHub Pages; called by `release.yml`, or by hand |
| `samples.yml` | `samples.json`, the start page's sample projects, attached to the latest release; also daily at 10:00 UTC |

- `gh workflow run <file> --ref <branch>`. `release.yml` takes `-f version=<version>` (what
  git describe prints, a commit, a branch or a tag) and one checkbox per platform;
  the first three take `-f run_tests=true`, `macos.yml` also `-f start_editor=true`.
  `gh run view <id> --log-failed` reads a failed job.
- The CI presets write to `develop/build/<preset>`; locally, the configured trees are the
  reference.
- Release: Windows uses the preset `windows-x64-clang-msvc-gnu`; Linux builds inside an Ubuntu
  container so a package needs no newer glibc than its release. Ubuntu 20.04 builds with
  libstdc++ 10 (no `std::bit_cast`) and a standalone Python for the web player. The Android and
  web players can be built once on Windows and shared by every package.
- Samples: every public `UnravelEngine-Sample-*` repository with a `sample.json` and a picture at its
  root is a sample; `.github/scripts/sample_catalog.py` documents the fields. Publishing a new version
  means raising `version` in its `sample.json`, by which the start page marks older copies "Update
  available". Run `samples.yml` by hand to publish a change before its daily run. Before a release,
  refresh the copy the editor ships from the clones (their `sample.json` and picture committed and
  pushed):
  `python .github/scripts/sample_catalog.py --local-root <clones folder> --output editor_data/samples/samples.json --thumbnails-dir editor_data/samples`.

## Packages

- `cmake --build <tree> --target package` writes the CPack zip of the runtime folder (the
  test runner, `data/tests` and unshipped executables left out).
- `cmake/check_package.cmake` refuses a package that lacks what the editor or a deploy needs,
  or whose players have another engine version than its editor:
  `cmake -DPACKAGE_ARCHIVE=<zip> -P cmake/check_package.cmake`, or `-DRUNTIME_DIR=<bin>` for a
  build's runtime folder (licence and notices are not checked there).
