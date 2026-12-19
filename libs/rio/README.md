# Rio · 64-voice 48 kHz mixer, WASAPI output, HRTF and game playback

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Play, stop, fade, gain | [1](#1-mixer--threads) `controller::play` · `stop` · `volume` |
| Rollback, predicted sounds | [1](#1-mixer--threads) `error::order` · confirmed ticks only |
| Device loss, endpoint choice | [2](#2-windows-output-riowindows) `wasapi::recover` · `routes.select` |
| 3D voice, headphones | [3](#3-spatial-voices-riohrtf) `.spatial={az,el,level,blend}` · `spatialize` |
| Cue timing, music tracks, emitters | [4](#4-playback-rioplayback) `timeline` · `tracks<Job>` · `sound_field` |

## 1. Mixer & Threads

- Core depends on Hoshino only · `rio.windows` adds shared/exclusive WASAPI, the only output paths · no file reader, stage policy or sim clock in the mixer
- One control thread owns registration and commands · one render owner consumes them · clip storage immutable until retirement completes · poll play replies regularly · full queue → error
- `submit` rejects `at` earlier than the last command with `error::order`, so rollback cannot rewind the mixer · trigger sounds from confirmed ticks or presentation, never inside a resimulated `step` · a predicted sound a correction cancels needs its own stop
- Stolen voice → 64-frame release tail · zero-length stop fade and bank retirement cut immediately → stop gameplay sounds with a short fade (64 frames) and fade voices before retiring their bank
- `controller::volume(…, ramp_frames)` for live gain changes · bus/master fades render whole blocks into per-bus scratch, ramp per sample
- `device_config::trace` takes `hoshino::trace_ref<rio::trace_event>` · reports overrun callbacks (ns spent) and starvation (samples) · sink must not block (doro's doesn't)

## 2. Windows Output (`rio.windows`)

- WASAPI thread joins MMCSS "Pro Audio" · service disabled → normal priority, trace `unprioritized` once with the Win32 error, `device_info::prioritized=false`
- One service worker runs `rio::wasapi::recover(output, routes)` · one producer calls `routes.select(key)`/`routes.read(snapshot)` · retry the current preference on later updates to coalesce bursts
- Key 0 follows the multimedia default · store the opaque 128-bit key from the snapshot, not name or index · read the active key separately
- During loss only the worker advances the mixer · request shutdown and join before destroying mixer, queues or banks · live output needs manual validation per device

## 3. Spatial Voices (`rio:hrtf`)

| Field | Range / effect |
|---|---|
| azimuth | clockwise from forward, −180…180° |
| elevation | −90…90° |
| level, blend | 0…1 · blend 0 = speaker panning · >0 mixes centered mono with binaural filtering |

- `ctl.play({.source=clip,.spatial={90,30,.5f,1}}, ctl.earliest())??` · after the accepted reply `ctl.spatialize(reply.voice,{-45,15,.7f,1},ctl.earliest())??` · omit `.spatial` for stereo · streams stay unfiltered
- Updates crossfade over 480 samples · stereo inputs averaged before filtering · impulse tail kept on natural completion
- SADIE II D1 decoded at compile time into read-only data · rejects delays beyond the 112-tap filter · each ear = seven AVX-512 FMAs · data is Apache 2.0: ship its license with linked titles

## 4. Playback (`rio:playback`)

| Type | Rule |
|---|---|
| `timeline` | schedules `timed_event`s at `origin + tick * frames_per_tick` (`reset`; 800 for 60 Hz) · drops repeats so replayed confirmed ticks never double · predicted ticks → `error::order` |
| `tracks<Job>` | two `feeder<Job>` slots: playing + replacement priming on its own worker · `commit` publishes on the music bus and retires the old bank · slot reused only after retirement completes |
| `stream_job` | copyable · `valid()` · `open()` → optional decoder with `pull` (interleaved stereo `int16`), `rewind`, `pitch_step` |
| `sound_field<Point,Players>` | `emitter` (owner, origin, following/fixed, world) → listener-relative `spatial_target` |
| `source_tracker` | `track` binds plays to replies via `on_reply` · `update` re-targets and stops sources whose owner respawned (`life`) or left view · focused player never in `visible`, exempt |

```cpp
rio::tracks<disc_music> music;
music.prepare(ctl, disc_music{&disc, id}, true)??;
if (music.ready()) music.commit(ctl)??;
sources.track(ctl.play({.source=clip,.spatial=target}, at), src, target, at + length);
while (ctl.poll(r)) sources.on_reply(r);
sources.update(ctl);
```

Build · test · bench: `rio`, `rio-windows`, `rio-tests`, `rio-bench` · `ctest --preset rio` · `rio_bench.exe --counters --epochs 31`
