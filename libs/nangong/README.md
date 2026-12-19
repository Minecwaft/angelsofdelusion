# Nangong · native Windows window, displays, Raw Input/HID, bindings and precise input

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Window, display modes, modal drag | [1](#1-window--displays) `window::open` · `pump(step)` · `configure` · `displays()` |
| Start input capture | [2](#2-capture--queues) `input<>` · `start()` · `shutdown()` |
| Drain events per tick | [2](#2-capture--queues) `through` · `seal` · `merge` · `read_baseline` |
| Actions, rebinding, axes, hats | [3](#3-bindings--axes) `bindings<Action>` · `discover` · `axis_map` · `radial` |
| Context switches, focus loss, overlays | [4](#4-ownership--focus) `input_gate` · `router` · `release_held()` |
| Sub-tick edges, aim, rollback input | [5](#5-precision--networking) `precision<N>` · `pointer_tick` · `action_history` |
| GameInput pads | [6](#6-gameinput-nangonggameinput) `gamepads<>` · `NANGONG_GAMEINPUT` |

## 1. Window & Displays

| Partition | Provides |
|---|---|
| `:events` | `report` · `sink` protocol reference · device descriptors · observations · single-owner `events` queues · `timeline` · `devices` · `state` |
| `:raw_input` | Raw Input `capture` thread · HID parsing · `enumerate` · `input<>` |
| `:display_modes` | `display_catalog<Options>` · `display_confirm<Options>` · apply, present, keep or revert |
| `:display` | `displays()` with modes + HDR · `label_atlas` GDI text |
| `:window` | native `window` · `modal_relay` · `window_state` |
| `:bindings` | calibration · transforms · `router` · `bindings` · `action_history` · `text_input` · `input_gate` |
| `:precision` | `precise_packet` · `precision` · `pointer_tick` |

- Create the primary `window` on the UI thread with a `nangong::sink` (gets synchronous events incl. during creation; context outlives the window) · `pump()` there, separate from graphics
- Drag/resize/system menu block inside the pump → `pump(step)` with a nonthrowing step runs it ~every 10 ms (`modal_relay`) · step never calls `pump`
- `configure(mode::windowed | borderless | exclusive, display)` · width/height = physical client or mode pixels · fixed client size: `open(..., false)`, `monitor()`, `configure(mode, display, true)` before showing · recheck work area/frame on monitor, display, DPI changes · exclusive changes the display mode; window shutdown restores it
- `surface()` gives instance + HWND for Aria · destroy the Vulkan surface first
- Production uses Hoshino + Windows 11 APIs only, no SDL · shared from its first title

## 2. Capture & Queues

- One capture owner per process, built at startup (`std::make_unique<nangong::input<>>(origin)`, `start()??`) · origin shared with the sim clock (`hoshino::clock::origin()`) · `input`/`events` allocate at construction only (OOM terminates under `madi::alloc`)
- Message-only window + event-driven thread · `strategy::hybrid` default (`individual`, `buffered` alternatives) · no affinity, polling or timer changes · `shutdown()` on the owner thread before releasing the sink · failed start unwinds · `status()` for registration and read errors · synthetic sources `ingest` without native capture; never mix producers
- `gameplay` and `ui` queues, one consumer each, 16,384 records (2.048 s at 8,000 events/s) · gameplay on, UI off by default (constructor switches after the trace sink) · drain `through(elapsed_qpc, visit)`; visitor failure keeps the whole interval, stage side effects until success · `seal` for tick deadlines · `merge(native, pads, until, visit)`: native wins ties, then sequence · retry `busy`
- `observation::time` = capture QPC (late callbacks land in the first open instant) · `source_time` telemetry only, 0 when unavailable · Raw Input has no hardware timestamp
- `enable(true)` discards the old epoch → `read_baseline(is_ui, snapshot)` before draining; rebase controls and camera from it · overflow latches a discontinuity on that queue only: read `stats()`, drop pending actions, release controls, reset queue, fresh baseline, rebase camera · `stats(elapsed_qpc)`: depth, peak, age, publication delay, late, drops, epoch
- 32 simultaneous devices · 64 KiB reads · HID: 16 KiB per descriptor, 512 indices, ≤ 256 caps per category · failed descriptor retires that device until unplug · `ignored_reports()`
- `enumerate` = cold snapshot · arrival device id = live slot + generation · never persist native handles · `state::apply` rejects retired generations · mouse keeps raw counts, absolute flags, wheel, buttons · keyboard scan codes with E0/E1 in bits 8/9, usage = virtual key · text arrives separately from the window
- Raw HID: generic desktop joystick, gamepad, multi-axis · device-local axis indices, title assigns layouts · no proprietary reports or XInput

## 3. Bindings & Axes

- `bindings<Action>` per player and context · `assign(preference, live_id)` · `detach(old)` before reassigning · `update` per event, `read` with previous held state · caller-selected repeat · optional curves, saturation, thresholds, signed gain, modifiers, two component indices · default transform = signed 16-bit
- Persist each reflected binding image under its action name (tagged families: binding 4, preference 2, axis 3; unknown skipped, missing defaulted, duplicates/type mismatches/old positional images rejected) · `preference::remember` via `preference_settings` · `reconnect` matches cold enumeration + live token; missing or duplicate serial → explicit selection
- `discover(prior_state)` excludes repeats and anchors axis movement; release/subthreshold → `no_input` · `conflict`, `rebind` · sharing a control or mixing key/axis needs both maps to allow it · `modifier_device` for cross-device chords (32 = primary)
- `axis_map`/`axis_settings`: unsigned trigger min = center · `pedals` splits a combined axis · `hat` 4/8 directions (state holds `hat_direction` 0 up … 7, −1 centred; binding `code` = hat index + 512 × direction; cardinals fire on adjacent diagonals) · `radial` dead zone + saturation · travel: `calibrated`, `range`, `threshold`, lower `release_threshold`, `binding::calibrate(axis)`, `timeline::set_neutral`
- `direction` resolves opposites from held press sequence numbers: neutral, first, last or fixed · `action_history<N>` snapshotted with gameplay, each packet appended once · chords and `ends_with` at 65,536 units per tick

## 4. Ownership & Focus

- `input_gate<Packet,Context>::route(packet, context, capture)`: a button belongs to the context that saw its press until release · context change or capture blocks held buttons and returns an empty packet · `Packet` has `held`/`pressed`/`released`, `Context` has `==`
- `bindings.release(router.route(focused, mask))` on ownership change (keyboard 1, pointer 2, controller 4) · keep physical state current under UI capture · suppress controls held across capture until released · `bindings::baseline` per device after a context change
- `focus` with `x == 0` → `input::release_held()` (Raw Input stops unfocused: releases keys, HID and mouse buttons, centres hats, keeps axes) · with GameInput also `gamepads::release_held()`
- `window_state`/`text_input`: committed UTF-8 apart from composition, `consume` clears · IME candidate in client pixels · clipboard UTF-16 on the window thread · `cursor(true,false)` leaving gameplay; reapply cursor prefs after focus returns · `window_state::active()`

## 5. Precision & Networking

- `precision<N>`: ≤ N ordered edges per tick with 16-bit fraction + title-quantized aim · identity = player, tick, ordinal
- `pointer_tick<N,OverflowMax>::collect(ordered span, aim transform, button map)` commits its checkpoint only on success · same-report movement and buttons share the post-move position · edge N+1 promotes to `precise_packet<OverflowMax>` (default 64; `std::get_if` in hot code)
- `collect_queue` with one reserved observation per slot, dedicated pointer queue only · over the limit → `last_failure()`, retry `overflow_policy::held_only`, then `action_history::rebase(tick, buttons)` · wholesale discard: reset queue + `discard_and_rebase`
- Store the incorporated checkpoint with the predicted packet · before camera prep `latest(device).since(incorporated)` = unapplied counts (`busy` → last coherent) · rebase after correction, focus change, teleport · checkpoints stay out of replicated data
- Sunna prediction callback gets tick + optional µs deadline (`sampling_clock`, shared epoch) · recorded packets immutable · `packet_tiers<2,16>`: 276-byte history slot · wire 16 B empty, 24 + 8/edge relative to prior aim, 16 + 12/edge absolute fallback · oversized snapshots project to held + absolute aim · size peer queues with `budget_for`

## 6. GameInput (`nangong.gameinput`)

- `-DNANGONG_GAMEINPUT=ON` (default OFF) · pinned 3.4.218 MinGW static loader · ship `tools/GameInputRedist.msi` with the PC installer · provisional: not for production until runtime loading, allocations, callback cost, latency and pairing are verified
- `gamepads` enumerates pads and arcade sticks at startup (arcade readings omit the six axes) · output callback configured before startup · `play(id, levels)` from an output thread (zero stops), quiesce before shutdown · serialized callbacks feed a separate stream · axes 0–3 sticks, 4–5 triggers · capture QPC orders gameplay · shutdown outside callbacks
- HID stays default · one `provider_route` per physical device, gate on accepted provider + generation · explicit cross-provider pairing, never by vendor/product alone

Build · test · bench: `nangong`, `nangong-tests`, `nangong-bench` · `ctest --preset nangong` · `ctest --preset nangong-reject` · tests never open windows or register devices
