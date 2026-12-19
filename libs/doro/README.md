# doro · bounded asynchronous logger, compiled formatting, trace sink

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Log a value or message | [1](#1-calls) `doro::LOG!(x)` · `LOGF!("{}",x)` |
| Start, stop, flush, level | [2](#2-session--options) `start({...})` · `stop()` · `flush()` · `set_level` |
| Drops, counters | [3](#3-delivery--limits) `stats()` `queue_full` · `oversized` · `no_slot` |
| Custom output | [4](#4-sinks) `sink_ref::bind` |
| Library or sim-tick reporting | [5](#5-library-traces--validation) `hoshino::trace_ref` · `doro::trace<Event>()` |

## 1. Calls

| Severity | Named values (+ optional leading literal) | Checked format |
|---|---|---|
| Trace · Debug · Info | `TRACE!` · `DEBUG!` · `LOG!` | `TRACEF!` · `DEBUGF!` · `LOGF!` |
| Warning · Error · Critical | `WARN!` · `ERROR!`/`error!` · `CRITICAL!` | `WARNF!` · `ERRORF!`/`errorf!` · `CRITICALF!` |

- Typed `__macro` declarations generated from annotated severity enumerators · always qualify `doro::` · lowercase error spellings coexist with the SDK's `ERROR`
- Filtering precedes argument evaluation · enabled calls evaluate each argument once, left to right · input only needs to stay readable during the call
- `LOG!("frame update", frame, position)` → `frame update frame=42 position=Position{x=1.5, y=2}` · line prefix: elapsed time on `hoshino::clock::origin()` (shared with `sunna::now()` and Nangong input), severity, thread id · warning+ adds file:line
- Snapshots arithmetic, enums (name or number), `std::chrono::duration` (count + unit, `16ms`), UTF-8 strings/views, bounded arrays, `std::array`, public aggregates incl. bases and nested views · pointer/reference member → compile error naming the field path
- `LOGF!` compile-time format: arithmetic/duration keep native formatting (`{:%Q}`) · enums/arrays/aggregates format as text · char arrays end at first NUL · explicit `string_view`/`u8string_view` may hold NULs · indexed/repeated fields, escaped braces, alignment, precision, dynamic width
- Encoder and renderer generated together by `inject_members` · rich fields use `std::vformat_to` · validate dynamic width and precision before formatting · no {fmt}

## 2. Session & Options

| Option | Default | Effect |
|---|---:|---|
| `producer_slots` | 32 | producer threads with reserved slots · departing thread's slot recycled after drain |
| `ring_bytes` | 65,536 | per producer incl. 8-byte headers · power of two · records padded to 8 (three `unsigned` = 24) |
| `console` · `file` | `true` · empty | stderr · append path · both may run |
| `threshold` | `level::info` | `doro::set_level` at runtime · `level::off` disables |
| `drain_quota` | 64 | records per ring per writer pass |
| `idle_wait` | 1 ms | 0 = active polling · backlog/flush/stop wake the writer |
| `clock` | `automatic` | invariant TSC when it agrees with QPC on every allowed CPU · `clock_source::qpc` forces QPC |
| `sink` | empty | caller-owned `doro::sink_ref` gets every batch too |

- `start()` allocates all queue storage · runs `doro::validate(options)` first · `too_many_files_open` = no TLS slot below 64 · `value_too_large` = `.doro` call-site section ≥ 8 MiB (~200,000 sites)
- `flush()` drains what each ring held at its snapshot, then flushes sinks · `stop()` closes admission, drains, flushes, joins · call before exit · both return `std::expected<void,std::error_code>` · writer/sink errors surface on later barriers while healthy sinks continue
- Automatic clock never blocks `start()`: direct-TSC QPC → exact TSC from the start · else QPC while the writer calibrates ~12 ms, then upgrades producers · rechecked every 250 ms, falls back to QPC on calibration or affinity change · per-producer monotonic µs
- Headers keep the low 40 bits of the stamp → exact while a record is < ~117 s (TSC) / 15 h (QPC) older than the writer's pass
- Link statically into the executable · no logging from DLLs (separate call-site section)

## 3. Delivery & Limits

- One SPSC byte ring per producer · one writer formats and writes · FIFO per producer only
- Producer path never heap-allocates, including the first call · `effects::forbid` rejects any call site that could allocate, free, do I/O, block, throw or reach unanalyzable code · argument expressions keep their own effects
- Producer state = one TEB TLS read, assigned at thread creation · up to 65,536 live threads · beyond → `no_slot`
- Full ring, oversized record or no slot → drop immediately, counted separately, writer prints a drop summary · one encoded input must fit its ring
- Adjacent mirrored views (`VirtualAlloc2`) keep wrapped records contiguous (default 32 rings = 2 MiB) · small rings or no mapping → checked split copies
- `stats()`: `accepted`, `written` (lines handed to sinks), `output_errors`, drops · readable after stop · fresh per session
- 64 KiB output batches, lines may span chunks · ring ≥ ¼ full → records copied to scratch and released before formatting · slot directory persists across restarts; arena, scratch and writer freed on stop

## 4. Sinks

- Console: `WriteConsoleW` (or `WriteFile` when redirected) · file: double-buffered IoRing on Windows 11 22H2+, else `WriteFile` · no CRT
- Any type with `write(std::span<const char>) noexcept` and `flush() noexcept` returning `doro::result` · `doro::sink_ref::bind(object)` is non-owning, reflection-generated from `sink_protocol` · object outlives the session

## 5. Library Traces & Validation

- Libraries never import doro: they report `hoshino::trace_ref<Event>`, whose `kind` enumerators carry `hoshino::trace_info{level, description}` · `doro::trace<Event>()` logs each event at its level with every field · `doro::log_stats(what, stats)` logs any stats struct on one line
- `World::open({.trace = doro::trace<reisa::trace_event>()})` · `sunna::host_config{.trace = doro::trace<sunna::trace_event>()}`
- Inside systems and the sim tick report through `trace_ref`; keep `LOG!` around the tick · traces can be off for determinism runs · rollback resimulation repeats log lines written in `step`
- `doro::validate(cfg)` checks every `[[=doro::bound{low,high,power_of_two}]]` member, returns the first offending field, works in constant expressions and on your own config structs
- `doro::testing` (clock, published/consumed cursors, `render<Format>(buffer, values...)`) is visible only to `doro.test` and `doro_bench.adapter` via `friend module`

Build · test · bench: link `doro::doro` · `doro-tests`, `doro-bench` · `ctest --preset doro`
