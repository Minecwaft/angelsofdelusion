# hoshino · workspace base: results, effects, containers, binary codec, platform, clocks, hashing

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Runtime failure | [1](#1-partitions) `hoshino::result<T,E>` (`std::expected`) |
| Hot/pure proof on a boundary | [1](#1-partitions) `[[=hoshino::hot]]` · `[[=hoshino::pure]]` |
| Pool, handle, ring, heap, map in the tick | [2](#2-containers--storage) `slot_pool` · `spsc` · `binary_heap` · `bounded_map` |
| Disc header, wire record, save envelope | [3](#3-binary-data) `byte_reader::record<T>` · `at{offset}` · `envelope` · `assign_members` |
| Settings/save schema, options menu | [4](#4-durable-records--options) `settings<Record,Family>` · `options_catalog` · `save::service` |
| Win32 / C API call | [5](#5-platform--c-apis) `inject_checked` · `owned_handle` · `publish_file` |
| Frame cap, timers, TSC | [6](#6-clocks--pacing) `frame_pacer` · `service_timer` · `tsc_calibrator` · `origin()` |
| State hash, RNG | [7](#7-hashing--rng) `state_hash128` · `lane_hasher` · `rng` · `fnv1a_64` |
| Non-virtual protocol reference, traces | [8](#8-protocol-references--traces) `interface_ref` · `trace_ref<Event>` |
| ZIP member | [9](#9-zip-hoshinozip) `hoshino::zip::view::parse` |

## 1. Partitions

| Partition | Provides |
|---|---|
| `:result` | `hoshino::result<T, E = std::error_code>` · public APIs pass their own error enum as `E` |
| `:effects` | `hot_effects` (no allocation, I/O, blocking, throwing, opaque calls) · `impure_effects` (also no static writes or nondeterminism) · `[[=hoshino::hot]]` / `[[=hoshino::pure]]` |
| `:jobs` · `:radix` | worker groups · bounded executors · radix sort |
| `:text` | Bounded text buffers · glob · status and label formatting · ASCII helpers · `hoshino::ascii` |
| `:memory` | virtual reservations · slabs · `memory::fixed_array<T>` · `copy_bytes_avx512` |
| `:containers` | `bitset<N>` · `spsc<T,N>` · `handle<Tag,Index,Generation>` · `slot_pool` · `sliding_window` · `binary_heap` + `heap::sift_up/sift_down/pop` · `next_generation` |
| `:dense` | `bounded_map<K,V>::open(capacity)`: ankerl reserved once, inserts never allocate · the only ankerl include |
| `:reflection` | `fixed_string` · enum names/descriptions · member traits · layout checks · `all_finite` · `assign_members` · `interface_ref` · callable discovery |
| `:binary` | `byte_reader/byte_writer<Policy>` · `at` · `load_le/load_be` · `check_record` · `wire_policy`/`wire_check`/`require_wire` · `wire_record` · `type_fingerprint`/`fingerprint_of` · `envelope<Magic,Version,Checked>` |
| `:delta` | `tail_mask(n)` · AVX-512 XOR delta codecs: sparse two-level bitmap (Sunna snapshots), 64-byte block (Reisa rollback), each with bound + scalar reference |
| `:format` | `format_value(text_buffer&, v, format_options)` · allocation-free, constexpr-capable · `bare_format` (Doro, madi.bench labels) vs qualified/quoted default (Madi failures) |
| `:tools` | bounded `text_buffer` · glob matching · reflected `cli::parse` |
| `:crc` | polynomial folding for ZIP CRC32 and Sunna CRC32C |
| `:hash` · `:rng` · `:clock` · `:trace` · `:platform` · `:win32` | see sections 5–8 |

- Depends only on std, ankerl::unordered_dense and pinned xxHash · every other library depends on it

## 2. Containers & Storage

| Type | Rule |
|---|---|
| `fixed_array<T>::open(n)` | checked allocation, empty allowed |
| `handle<Tag>{}` | generation 0 = null · `next_generation` skips zero |
| `slot_pool<T,Tag,N>` | fixed: lowest free slot · `slot_pool<T,Tag>::open(n)`: free stack, dense values, `live_slots()` · both reject handles after erase · callers with fences or external ids control reuse timing |
| `sliding_window<512>` | bit i = `newest - 1 - i` arrived · `mark(seq)` · newest- or base-anchored |
| `binary_heap<T,Less,N,Indexed>` | `push_or_decrease` indexed decrease-key |
| `spsc<T,N>` | one producer, one consumer · batch push publishes together, can reserve control space · `peek` copies, `drop` advances · acquire/release ordering, shared paths compiler-checked |

```cpp
auto peers = hoshino::slot_pool<peer, struct peer_tag>::open(64)??;
auto id = *peers.emplace();
for (auto slot : peers.live_slots()) service(peers[slot]);
```

## 3. Binary Data

- One codec for wire messages, disc records, log payloads and saves · the policy type maps failures into the library's error (`norma::binary_errors`, default `std::error_code`)
- `record<T>()`: endian-annotated members (`big_endian`, `dual_endian` stored LE then BE and must agree) · `[[=hoshino::at{offset}]]` places a member from the record start, others follow sequentially · non-integral trivially copyable members read as little-endian object bytes · two members on one offset is a compile error (one `at` on a multi-member declaration) · writer rejects `at`
- `reflection::assign_members(to, from)` copies each `from` member into the same-named `to` member · missing namesake → compile error · `reflection::all_finite(v)` recurses public fields, bases, arrays
- `wire_policy` accepts or rejects bool, floats, bases, padding, nested records needing a marker, a forbidden type · `wire_check` → `wire_fault` + message · `[[=hoshino::wire_record{}]]` satisfies every family's marker (`ibuki::vec3`)
- `envelope<Magic,Version>`: 16-byte header (magic, revision, header size, payload size) + payload + XXH3-128 trailer · `open` accepts revisions ≤ `Version`, reports which · `Checked=false` drops the trailer for process-local images
- `[[=hoshino::packed{28,4}]]` checks size, alignment, trivial copyability, no padding · `check!(expr)` captures spelling + result in one evaluation

```cpp
struct grid_header {
    [[=hoshino::at{12}]] float zoom;
    [[=hoshino::at{28}]] point start;
};
auto h = hoshino::byte_reader<norma::binary_errors>(bytes).record<grid_header>()??;
if (!hoshino::reflection::all_finite(h)) return fail();
hoshino::reflection::assign_members(layout, h);
```

## 4. Durable Records & Options

- `hoshino.settings` `settings<Record,Family>`: nonzero family stable across compatible edits · ≤ 256 top-level fields keyed by member-name hash · missing → initializer · skips unknown · rejects duplicate ids, bad lengths, incompatible types, unknown families · nested aggregate layout change needs a new field or family · ranges validated by the app
- `signed_settings<T,Family,Tag>` wraps it in `envelope<Tag,1>` · calls `valid()` on encode and decode · rejects pre-envelope images · optional 4th argument adapts an old schema to a new record
- `[[=hoshino::options_catalog<Setting>{}]]`: members annotated with the title's `Setting` (`tab`, `row`, `low`, `high`, `owner`) become entries · `hoshino::options<Prefs>` gives `table` (rows per tab for owners and guests), `dispatch(prefs,i,visit)`, `visit`, `in_range` · duplicate rows on a page → compile error
- `hoshino::save::service<Store>` runs one storage request at a time on a background worker · `save::exists`, `save::read<Codec>`, `save::publish<Codec>` (8 KiB records, atomic replacement)

```cpp
using codec = hoshino::signed_settings<preferences, 1, 0x31534a4du>;
auto bytes = codec::encode(prefs)??;
auto restored = codec::decode(bytes)??;
```

## 5. Platform & C APIs

- `:platform` is the one Win32 layer: handle/view ownership · UTF-8 paths (`widen_utf8` rejects malformed) · `open_read`, `read_at`, `final_path`, `map_whole`, `prefetch`, `guarded_copy`, `map_read` · events, threads, `srw_lock` · CPU topology + brand · `shared_memory<T>` · `mirror_mapper` · `com_ptr`/`com_apartment` · standard streams · address waits · `surface_handles`
- `win32::owned_handle` (closed by `CloseHandle`) · `win32::mapped_view<T>` (from `MapViewOfFile`) · pass `.get()` to borrowers · leave standard handles and raw input device ids alone
- `read_file(src, scratch)??` · `publish_file(dst, bytes, overwrite)??` writes an exclusive `.pending` sibling, flushes, closes, renames · `false` rejects an existing destination · blocking: loader/service threads only
- `inject_checked` generates `result`-returning wrappers in the binding module's namespace:

```cpp
constexpr hoshino::win32::adapter adapters[]{
    {^^::CreateEventW},                                         // HANDLE → null
    {^^::closesocket, fails::socket_error, ^^::WSAGetLastError},
};
consteval { hoshino::win32::inject_checked(^^checked, adapters); }
```

| Return type | Deduced convention |
|---|---|
| `HRESULT` · `NTSTATUS` · `BOOL` · `VkResult` · pointer/handle | `hresult` · `ntstatus` · `zero` · `negative` · `null` |
| other (must be named) | `invalid_handle` · `invalid_count` (`UINT(-1)`) · `socket_error` (error from the 3rd entry) · `status` (return is the code) · `zero`/`null` for counts |

## 6. Clocks & Pacing

- `clock::origin()`: process timeline, one QPC value on first use (call early in `main`) · Doro times, `sunna::now()` and Nangong input count from it · `ticks_to_ns`/`ticks_to_us(diff, freq)`
- `clock::make_timer()` · `arm_timer(timer.get(), due_100ns)` (negative = relative) · `service_timer::wait(µs)` between polls, falls back to sleep, no spin tail
- `frame_pacer::limit(rate)` before input: absolute QPC deadlines with fractional ticks, skips missed periods · `reset()` after suspend · `reset(prev_start_qpc, rate)` on cap change · rate 0 removes the deadline
- `frame_pacer::pace(handles, cpu_ticks, gpu_ticks)` with the window's `surface_handles`: DWM refresh timing, waitable timer, final 350 µs spin · false → use swapchain pacing · `reset()` on resume or display change
- `tsc_calibrator`: exact from KUSER_SHARED_DATA when QPC maps to TSC, else two-sample calibration · `start()`/`finish()`/`measure()` → `{hz, anchor, exact}`
- Native windows, displays and input live in Nangong

## 7. Hashing & RNG

- `state_hash128`: runtime XXH3-128, unseeded by default, deterministic comparisons only · `lane_hasher` streams the same bytes allocation-free · persist low then high word · not constexpr
- Sunna fingerprints include `XXH3-128/v1` · Reisa sector files store both words · compile-time ids: `fnv1a_32`/`fnv1a_64` · `fnv64::append` raw bytes, `add` integers as 8 LE bytes or length-prefixed strings
- `hoshino::rng`: SplitMix64, one trivially copyable word, rolls back with the simulation

## 8. Protocol References & Traces

- `[[=hoshino::interface_ref{"sink_ref"}]]` on a protocol of undefined noexcept members injects `sink_ref`: non-owning `{object, table}`, no base class or virtuals, forwarding declarations cloned from the protocol (P3420)
- `trace_ref<Event>` references any `on_trace(const Event&) noexcept` sink, proven hot at `bind()` · `trace_info`/`trace_level` annotate event kinds · `message`/`level_of` read them · `doro::trace<Event>()` is the doro sink

## 9. ZIP (`hoshino.zip`)

- Separate target `hoshino::zip` (binds Zstandard): single-disk ZIP32, stored + Zstandard, ≤ 256 entries, ≤ 128 MiB, local/central headers cross-checked, member ranges disjoint · cold path, allocates

```cpp
auto archive = hoshino::zip::view::parse(bytes)??;
auto data = (archive.find("eeMemory.bin")??).unpack(32u << 20)??;  // CRC-32 checked
```

Build · test: link `hoshino::hoshino` · `hoshino-tests` · `ctest --preset hoshino` (tests call real Win32 APIs in documented-failure ways and check the reported codes)
