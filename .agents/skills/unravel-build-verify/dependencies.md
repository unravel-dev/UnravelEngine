# First-party library suites and bgfx

The rules (what may be edited, where a library's tests go, who commits a submodule) are in
`deps/AGENTS.md`. This file holds how.

## A first-party library's suite

The engine tree builds no library's tests. A library's suite builds from that library's own folder,
where it is the main project and its tests default on. That build is the one tree outside the
configured trees: put it in the session scratchpad, not in the repository.

```bash
cmake -S deps/threadpp/threadpp -B <scratch>/threadpp -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build <scratch>/threadpp
<scratch>/threadpp/bin/threadpp_test
```

- Test executables: `threadpp_test`, `audiopp_test`, `ospp_test`, `hpp_test`, and
  `monopp_test` for dotnetpp.
- `threadpp`, `audiopp` and `dotnetpp` test with suitepp (`TEST_CASE`, `EXPECT`, header
  `suitepp/suite.hpp`); `ospp_test` and `hpp_test` are plain programs. A library gets suitepp the way
  audiopp has it: the submodule `3rdparty/suitepp`, added inside the `BUILD_<LIB>_TESTS` block.
- dotnetpp: configure once per backend (`-DDOTNETPP_BACKEND=coreclr` and `mono`) and build
  `copy_resources monopp_test`. `copy_resources` copies `tests/managed/*.cs` into
  `bin/managed`, which `monopp_test` compiles when it runs, so a stale copy fails new tests.
  Some checks run on CoreCLR only.
- A MinGW build runs with the MinGW `bin` folder on `PATH`: its runtime DLLs are not copied.

## Native dialogs

`deps/filedialog` is the editor's API for file dialogs and message boxes. The CMake option `FILEDIALOG_BACKEND`
says what shows them: `OSPP` (the default; `os::file_dialog` and `os::message_box`, over SDL) or `TFD`
(tinyfiledialogs, for a system where the others misbehave). TFD refuses texts with quotes. Once the OSPP dialogs have
been checked on Windows, macOS and Linux, remove TFD with the option and `backend/backend.h`, and fold
`backend/ospp.cpp` into `filedialog.cpp`.

- A check without a person at the screen, on Linux: a script named `zenity` first on `PATH` that prints a path,
  and `SDL_FILE_DIALOG_DRIVER=zenity`, else the desktop's own dialog opens.

## bgfx

How it is wired (`deps/3rdparty/bgfx/CMakeLists.txt` and the two `.cmake` files beside it say why):

- `deps/3rdparty/bgfx/bgfx` is the bgfx.cmake fork (a submodule). Its `CMakeLists.txt` pins bx, bimg
  and bgfx; the engine reads the bgfx and bx pins from it and adds a patch step.
- Build options (`BGFX_CONFIG_*`) are definitions in `deps/3rdparty/bgfx/CMakeLists.txt`, never
  patches. bimg has no patch step: a bimg build fix is a definition on its target there, as
  `NOMINMAX` on `bimg_encode`.
- The editor's ZIP reader (`editor/core/archive/`) builds the miniz sources of the bimg checkout a second
  time, as bimg leaves the archive part out. `zip_miniz.h` renames the functions both builds hold: a
  duplicate `mz_*` or `tinfl_*` symbol after a pin move joins its list.
- The checkouts are `bgfx-src` and `bx-src` under the tree's `FETCHCONTENT_BASE_DIR` (default
  `<tree>/_deps`; the player sub-builds have their own). Each configure resets a checkout whose pin or
  patch set changed and applies `deps/3rdparty/bgfx/patches/*.patch` in name order, failing on the
  first one that does not apply. A change to the set rebuilds bgfx and everything that links it.
- A bgfx or bx from `BGFX_DIR` / `BX_DIR` or `FETCHCONTENT_SOURCE_DIR_BGFX` / `_BX` is built
  unpatched.

Moving the pin:

1. Move the fork first: fast-forward it to upstream bgfx.cmake. Only when a needed fix is newer
   than upstream's pins, move bgfx, bx and bimg together to matching heads; moving only the inner
   pins can break the fork's CMake files. The fork's commit and push and the engine's
   submodule pointer are the user's.
2. Re-configure each tree: the patches apply again and stop the configure when one fails. Regenerate
   it by applying the set in order to the new source in a scratch git repository and taking
   `git diff` per patch; drop a patch or a bimg definition upstream took.
3. When `BGFX_SHADER_BIN_VERSION` changed, bump `ex::get_format_version<gfx::shader>()` in
   `engine/engine/assets/impl/asset_extensions.h` so every shader compiles again.
4. When bgfx's `src/video.h` changed, compare `getVideoStreamDesc` and `peekVideoStreamDesc` with
   the video importer's own copy (`editor/core/asset_compiler/importers/video/stream_headers.cpp`,
   the user's choice: bgfx's refuse streams its GPU decoders do not take). A changed format bumps
   `ex::get_format_version<video_clip>()`. Compare `getDecodableCodecCaps` with
   `is_gpu_decodable_video_format` (`engine/engine/video/video_stream.cpp`), which the project audit
   reports clips by.
5. Build everything and run `eshader files` and `render feature shaders`; rendering checks
   are in `unravel-rendering`.

Writing a patch:

- Edit the checkout, then write a plain-text description, a blank line and `git diff -- <files>`.
  Line endings LF.
- A bx patch goes into a `bx` folder inside `patches/`; create it for the first one.
- A new patch reaches a tree at its next configure, or at once:
  `cmake -DSOURCE_DIR=<checkout> -DPATCH_DIR=deps/3rdparty/bgfx/patches -P deps/3rdparty/bgfx/apply_patches.cmake`.
