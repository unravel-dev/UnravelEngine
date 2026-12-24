---
name: unravel-audio
description: >-
  UnravelEngine audio: the audio system and mixer, the voice pool, audio source and listener
  components, one-shots, 3D falloff, device loss, and the audiopp library with its miniaudio
  backend. Use when sounds do not play, cut out, start together, pan or fade wrong, when the
  device is lost, or when editing deps/audiopp.
---

# Unravel audio

Covers `engine/engine/audio/` (system, mixer, voice pool, device watch, components) and the
first-party library `deps/audiopp/` the engine plays through.

## Gotchas

- The engine plays through miniaudio alone: `deps/audiopp/CMakeLists.txt` forces it for the
  editor and every player. OpenAL Soft is under the LGPL and stays out of engine builds; the
  backend is a build choice, never a project setting (`--audio-backend` falls back to the default
  with a warning when the build lacks the one it names).
- audiopp's public classes never name a backend; backend code lives in one folder per backend
  under `deps/audiopp/audiopp/audiopp/impl/`. miniaudio's `voice_node` pan law, distance
  gain and filters are measured to match OpenAL Soft's, and audiopp's parity tests say when a
  change moves the mix. HRTF exists on OpenAL only.
- `audio_voice_pool` (`audio_system::get_voices()`) owns every voice: one-shots (`play`,
  addressed by slot + generation ids, so a finished voice's id is harmless) and component
  voices (`acquire`, held through a move-only `audio_voice_handle` whose copies are empty and
  which goes inert once the pool is gone). A voice is its settings (`audio_voice_params`) and,
  while it is heard, an `audio::source`. Nothing else in the engine creates a source; the
  editor's clip preview has its own (`inspector_assets.cpp`).
- `audio_source_component` holds settings and a voice handle, never a source. The pool refuses a
  clip without a sound (`asset_handle::get` returns the shared empty asset, never null).
- Playing a sound and changing it only store what should be. `audio_voice_pool::update` applies it and
  gives out the sources, once a frame at `frame_update_priority::audio`, after every script: a script
  sets a one-shot's range, falloff and pitch after `PlayOneShot`, and the cap has to judge the sound by
  all of it, from where the listener is this frame. Nothing else creates, takes or writes a source.
- The voice cap (`settings.audio.max_voices`) counts the voices with a source; the ones that go first
  by `is_freed_before` do without: one nobody hears, then lower priority, then the quieter (a loop
  weighs four times its gain, a voice that waits half of it, so that two equal ones do not swap every
  frame), then one-shots, then the older. A one-shot without a source ends. An owner's voice waits: it
  counts on through its clip and is heard again when it ranks high enough. So a voice that is alive and
  playing can have no source: ask `get_source` for null, and read positions and lengths from the pool,
  never from the source.
- The pool computes a voice's whole gain itself, the distance included
  (`audio_attenuation::get_gain`: linear, logarithmic or a curve), because it ranks by it. Sources
  run with the library's rolloff at 0. Only spatial clips in mono get quieter with the distance: the
  library places no stereo clip. One-shots start linear over 1..20 m.
- Gains pass `clamp_audio_gain` (0..1, NaN becomes 0) and settings the pool's `make_usable` before
  they reach a source.
- Scripts play one-shots with `Audio.PlayOneShot` (2D, or at a position), never through a
  temporary entity per sound.
- A device has one listener: every active `audio_listener_component` writes it each frame, and
  the last one in view order wins. A scene keeps one listener active.
- A lost device (unplugged headphones; on Android any route change) waits through
  `audio_device_watch`, which paces `device::reconnect` (at once, then waits doubling from 1 s
  to 8 s). Sources hold their position (`device::holds_sources_on_disconnect`), and
  `release_unheard_voices` ends the non-looping voices that have not played a sample, which
  would otherwise all start together when the device returns.
- No backend can be told to disconnect: tests pause the device instead, and a real unplug or
  route change is a manual check.
- Listeners follow scaled time; bus and voice fades run on unscaled time (they go on under
  `Time.timeScale` 0 and hold while the simulation is paused); the device watch runs on real
  time. A voice that waits counts the time the device mixed (`audio_system::take_mixed_seconds`:
  real time from update to update, none while the device is lost or paused), or it would come back
  out of step with the loops that were heard. A fade's first advance counts nothing: it is in the frame that started it.
- Audio CPU on a phone is never read from a Debug player (skill
  [unravel-debugging](../unravel-debugging/SKILL.md)).
- On the Android NDK `ma_uint64` is `unsigned long long` and `std::uint64_t` is
  `unsigned long`: `std::min` across the two compiles everywhere else and fails there.
- A miniaudio node with several output buses needs every bus read in equal chunks, so the
  graph runs with a fixed processing size.

## How it works

- `audio_system` owns the device, the mixer (master and bus gains, bus fades) and the play-mode
  hooks. Sources that autoplay start in the scene-system band, so scripts find them playing; the audio
  band after the scripts hands the pool the cap, the listener's position, the voices' positions and
  the fades, then updates it.
- A source component plays only while its entity is active: creation or activation calls
  `on_play_begin` (voice reset, autoplay armed), destruction or deactivation calls `on_play_end`
  (voice stopped).
- The pool pauses, resumes or stops every voice with play mode. An app going to the background
  pauses the device itself, so every source keeps its position.
- Clips are `audio_clip` assets (`.ogg`, `.wav`, `.flac`, `.mp3` sources); their binary
  layout is in `engine/engine/meta/audio/audio_clip.cpp`, and a layout change bumps
  `get_format_version<audio_clip>`.

## Procedures

- A change in audiopp: build audiopp's own tree (`deps/audiopp/audiopp`, its
  `CMakePresets.json`; `BUILD_AUDIOPP_TESTS` is on there and both backends build) and run
  `audiopp_test`: it renders pan, distance, filters, pitch and every effect offline on both
  backends and compares them. `--bench` measures the two side by side.
- A level check on an effect asserts the level first: an effect that is silent on one side
  reads 0 on both backends, and a dB comparison of two zeros passes.
- A new source setting: `audio_voice_params` and the pool's `apply_to_source` or `get_gain`, the
  component, its reflection
  (`engine/engine/meta/ecs/components/audio_source_component.cpp`) and the C# component
  (`engine_data/data/scripts/scene/components/AudioSourceComponent.cs`) together
  (cross-cutting list in AGENTS.md).

## Verify

- `unravel-tests --suite audio` runs "audio voice pool" (it opens each backend's null device
  itself; the runner has no audio device) and "audio clip encoding".
- `audiopp_test` after any change in `deps/audiopp/`.
- Play-mode smoke: a source plays and attenuates as the listener moves, one-shots play, ending
  play stops every voice. The profiler scope is `Audio/System Update`.

## Entry points

| Purpose | Path |
|---------|------|
| System and mixer | `engine/engine/audio/ecs/systems/audio_system.h` |
| Voice pool, cap, waiting voices | `engine/engine/audio/audio_voice_pool.h` |
| Falloff shapes | `engine/engine/audio/audio_attenuation.h` |
| Device loss pacing | `engine/engine/audio/audio_device_watch.h` |
| Components | `engine/engine/audio/ecs/components/audio_source_component.h`, `engine/engine/audio/ecs/components/audio_listener_component.h` |
| Clips | `engine/engine/audio/audio_clip.h` |
| audiopp device and backends | `deps/audiopp/audiopp/audiopp/device.h`, `deps/audiopp/audiopp/audiopp/impl/miniaudio/` |
| Engine build of audiopp | `deps/audiopp/CMakeLists.txt` |
| C# API | `engine_data/data/scripts/audio/Audio.cs` |
