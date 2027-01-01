---
name: unravel-debugging
description: >-
  Investigates UnravelEngine bugs, crashes, hangs and slowdowns: reproducing on the user's
  scene and settings, logs and crash dumps, re-entrant waits, the profiler (CPU scopes, GPU
  passes, stats overlay, GPU eviction), player GPU logs, and A/B measurement discipline. Use
  for a bug report, crash, regression, frame drop, memory pressure, "does not reproduce", or
  before claiming a fix or a speed-up.
---

# Debugging and measuring

Finding the cause of a bug, crash or slowdown and proving the fix or the speed-up. Owns the
profiler (`engine/engine/profiler/`) and its panel (`editor/editor/hub/panels/profiler_panel/`).
Measurement discipline and timing setups: [measuring.md](measuring.md). Each area's own traps
stay in its skill (GI and shader measuring: `unravel-rendering`); starting and driving an
editor: `unravel-editor-mcp`.

## Gotchas

Reproducing

- Reproduce under the conditions the user named - their object, their scene state (a
  screenshot is a state), their settings read back - and replay the engine's own code path
  against that state before choosing a cause. An effect found under other conditions is a
  different bug.
- A screenshot also names a camera: measure at that view (the scene's Game camera when the
  screenshot shows its view), not where the effect is easiest to measure. A fix judged in
  another part of the scene is judged on another bug until it moves the numbers at the
  user's view.
- Change the user's scene with reversible operations only. A reference frame comes from
  moving the object far away and back, never from deactivating or deleting it: a full atlas
  or pool can refuse it on its return.
- Before reading an instrument's silence as "never happens", make it report something: the
  profiler records nothing until recording starts, and a debug view or a log needs its switch.
- List an engine bug only after an isolated repro (one test entity or emitter, its state
  queried, a before and after capture); otherwise report it as unverified.
- A search hit is not a use: read the matched line before saying code calls something. It can
  be commented out, in another platform's `#if` branch, or built only into a tool.
- A fix adds no persistent state (settings, caches, remembered values) the user did not ask
  for; ask first when it seems to need some.

Crashes, hangs and logs

- An intermittent crash in code that is correct in isolation has a trigger. A blocking
  threadpp call (`wait`, `wait_for`, `sleep_for`, a future's wait, a blocking asset load) runs
  the queued tasks of its thread where it blocks; only on-process tasks (`invoke_on_process`,
  `async_on_process`) wait for the thread's own `process()`
  (`deps/threadpp/threadpp/threadpp/thread.h`). List what can run in between (MCP tool jobs
  posted to the main thread, asset watcher re-syncs, events), trace it with stack-printing
  breakpoints on the destructive entry points (cdb), then build a stress that drives that
  interleaving. Do not loop restarts. Work that frees state others hold across a wait is queued
  with `invoke_on_process`.
- `CrashLog.txt` lies beside `Log.txt` and is append-only, older crashes above: the crash just
  reproduced is the last `FATAL CRASH` block, or `FATAL TERMINATE` for a C++ exception that nothing
  caught. On Windows `CrashLog.dmp` beside it is the last crash's minidump.
- A lost device logs `[Device Lost]` with the driver's cause; at the end of that frame bgfx
  moves to its Noop renderer and the program runs on, drawing nothing. The next frame the engine
  raises `on_graphics_device_lost`: the editor stops play and asks in a system dialog whether to
  save, then restarts or quits (`editor_actions::recover_from_lost_device`). A crash right after
  the loss is an object created in that frame and used although it failed (bgfx patch 0007 for
  D3D12 pipeline states).
- The editor and the runner write `<bin>/Log.txt`, rewritten by the next program started from
  that folder; a player writes `user:/logs/Log.txt`, or beside its binary with `--log-here`
  (always on Android). The file is flushed only on errors: reading logs and waiting on an
  editor are in `unravel-editor-mcp` ("Logs and waiting").
- Count what should exist (compiled files per source, entities per scene) rather than trusting
  a silent log.
- When the task is "errors in the log", fix every warning and error of that subsystem,
  including the ones that were there before, and check a whole run: project open, play, stop.

Changing code

- A call that looks duplicate can be on purpose: read its history (`git log -L`, blame) and
  every sibling call of the API, and measure the behaviour before and after removing it.
- When a standard unit or API does not do what its definition says, check what the engine
  feeds it before writing a workaround, and before turning a workaround into guidance.
- A comment that says why a better option is left out (encode time, memory, a driver bug)
  records a decision. Bring it as a question with its cost measured, never as a clear win; a
  documented guard needs its reason disproved before it goes.
- A check that passes must be able to fail. Before citing one, know what it would show if
  the thing were broken: binaries confirmed rebuilt, a pattern that cannot match something
  else, code the test actually reaches.

Performance

- Read the stats before optimizing: a CPU-bound and a GPU-bound frame need different fixes.
  The stats overlay and MCP `stats_get` count draw calls without the editor UI.
- Measure GPU costs with vsync off (`--novsync`, or MCP `editor_set_frame_pacing` with
  `vsync: false`): under vsync the GPU idles between frames, pass times read about twice as
  high, swing between launches and do not add up. Judge visual quality with vsync on.
- Deferring slow work to first use (program links, distance-field bakes) moves the stall into
  play. Make the work cheaper or move it to loading, the asset compile or the deploy, and say
  which frame pays.
- Measure the premise first, take a baseline in the same session, and prove the changed path
  ran: [measuring.md](measuring.md).

## How it works

- Profiler (`engine/engine/profiler/profiler.h`): each thread records `APP_SCOPE_PERF` scopes
  into its own ring, and the main thread takes the finished ones once a frame; neither side
  waits. A scope still open then (the render thread's) shows in a later frame, and events are
  dropped only while the main thread has a full ring to take.
- Scripts: while the profiler records, each script type has a scope per kind of call, such as
  `Script/Update/Enemy`, with the managed memory it allocated (`ScriptScopes` in
  `engine_data/data/scripts/system/Profiler.cs` lists the kinds). The collision, animation and UI
  callbacks have none: their time lies in the scope that raised them. While nothing records, a
  script's scope costs one flag (`script_system::update_script_profiling`).
- An open scope holds back every event of its thread until the outermost one closes. So a scope a
  script opens (`Profiler.Scope`), which may stay open across an `await`, is a span added whole
  when it ends (`performance_profiler::add_span`), never a `profile_begin`.
- `summarize_frames` (`engine/engine/profiler/profile_summary.h`) adds up frames for the panel's
  Scopes table and for MCP `profiler_get_cpu_scopes`: time, self time, calls and allocations per
  scope and thread name. It works out what holds what from the times, not from the stored depth.
- MCP: `profiler_get_cpu_scopes` reads the newest frame; pass `frames` (up to 256) to average.
  It starts a stopped profiler, so its first call returns no frames. `profiler_get_gpu_passes`
  needs `enable: true` once and reads one frame: average several calls. `stats_get` returns what
  the overlay shows, with GPU memory by type (`memory.by_type`).
- Players: `--gfx-profile` logs every render pass's GPU time every few seconds,
  `--gfx-frame-log` the frame and GPU frame times without per-pass timers, `--gfx-stats` draws
  bgfx's statistics over the frame (`--gfx-stats-gesture`: a four-finger tap toggles them), and
  `--gfx-disable <features>` renders as a device without those features would
  (`engine/engine/rendering/renderer.cpp`).
- GPU paging (what drops, the budgets, its stats, testing it under real pressure):
  [gpu-paging.md](../unravel-rendering/gpu-paging.md).
- Crash handlers (`engine/core/crash/crash.hpp`): SEH and CRT signals on Windows, `sigaction`
  elsewhere, and `std::terminate`; a crash-safe write to the crash log comes first, then the
  minidump.

## Procedures

- A bug or a crash: collect the user's conditions (scene, object, edit or play mode, settings,
  platform, `Log.txt`, `CrashLog.txt`), reproduce there on an editor you started
  (`unravel-editor-mcp`), then reduce to an isolated repro. When practical, add the failing check
  to the area's suite before the fix (`unravel-build-verify`, test-suites.md). Verify under the
  user's conditions again: enter and leave play mode, and save and reload when data is involved.
- A slowdown: `stats_get` or the overlay says CPU or GPU bound. CPU: `profiler_get_cpu_scopes`
  with a prefix, and `APP_SCOPE_PERF` scopes added where the time is unaccounted. GPU:
  `profiler_get_gpu_passes` with vsync off. Measure the attribution before building the fix, then
  A/B as [measuring.md](measuring.md) says.
- The report: the root cause in one sentence, the fix, what was verified and what was not.

## Verify

- Profiler code: `unravel-tests --suite "profiler threads"` and `--suite "thread cpu"`; build
  `editor` for the panel.
- A fix: the user's repro passes, the area's suites pass, and the check that pins the fix
  fails without it.
- A speed-up: an interleaved same-session A/B shows it ([measuring.md](measuring.md)).

## Entry points

| File | What it holds |
|------|---------------|
| `engine/engine/profiler/profiler.h` | rings, capture gate, scope macros, frame snapshots |
| `engine/engine/profiler/profile_summary.h` | what each scope cost over a set of frames |
| `editor/editor/hub/panels/profiler_panel/profiler_timeline_panel.cpp` | the profiler panel |
| `editor/editor/hub/panels/profiler_panel/profiler_scope_table.h` | its Scopes table |
| `editor/editor/hub/panels/viewport_stats_overlay.cpp` | the stats overlay |
| `editor/editor/system/mcp/mcp_tools_editor.cpp` | `stats_get`, `profiler_get_gpu_passes`, `gpu_eviction_test`; the CPU scopes are in `mcp_tools_viewport.cpp` |
| `engine/core/crash/crash.hpp` | crash handlers, crash log, minidump |
| `engine/core/logging/logging.cpp` | log sinks, flush on errors |
| `engine/engine/engine.cpp` | log files, frame loop order |
| `deps/threadpp/threadpp/threadpp/thread.h` | what blocking calls run |
| `engine/engine/rendering/renderer.cpp` | graphics command-line options |
