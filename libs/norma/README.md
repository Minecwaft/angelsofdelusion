# Norma · disc images, ISO 9660, PS2 containers, ADPCM and MPEG-2 readers

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Open a disc, find a file | [1](#1-reading) `disc::open` · `iso9660::mount` · `fs.find` |
| Read bytes, headers, records | [1](#1-reading) `source` · `norma::cursor` · `read_exact` · `load<N>` |
| What a format covers | [2](#2-profiles) TIM2 · VAG · ELF32 · SYSTEM.CNF · GS · PSS · SPU2 |
| Movie decoding | [3](#3-mpeg-2-video) `mpeg2::decoder` · `to_rgba` |
| Batched loader reads | [4](#4-prepared-loading) `mount_indexed` · `asset_set<...>` · `batch_reader` |
| Limits, budgets | [5](#5-budgets) `norma::limits` |
| CLI, fingerprints, reports | [6](#6-tools--reports) `norma_tool` · `norma.report` |

## 1. Reading

- Link `norma::norma`, import `norma` from tools and loaders · depends on Hoshino, std, Win32 · no renderer, audio, window or network · generic disc, binary and common PS2 container readers live here; proprietary layouts and gameplay meaning stay in titles
- `auto disc = norma::disc::open(image)??; auto fs = norma::iso9660::mount(disc)??; auto file = fs.open(fs.find(asset)??)??; auto tex = norma::tim2::open(file)??;`
- `open_file(path)` for loose files · `source(as_bytes("..."))` or a byte span for tests · `subrange({begin,length})` relative · `read_exact`/`load<N>` check containment · `stream(scratch, consume)` reuses scratch (consume before returning) · `materialize(budget)` copies explicitly
- `norma::cursor` = `hoshino::byte_reader<norma::binary_errors>`: endian fields, bounded strings, `record<T>()` with `big_endian`/`dual_endian`/`at` · failed reads keep position
- Ownership: file sources share a backend with a move-only handle that subranges keep alive · memory sources borrow immutable, stationary bytes · names/spans/views need their parser alive · file/archive ids are scoped to their generation; re-resolve after reopen · `detail` is private
- `writer`, `producer` and report hooks borrow via `std::function_ref` · producers run synchronously during publication: `norma::publish_file(path, false, [&](const norma::writer &w) { return w(payload); })??`
- Concurrency: publish mounts/catalogs only after construction · explicit-offset reads · each worker owns output, scratch, optional `reader_stats` · never mutate an archive during reads · open multi-extent files once on the loader · no I/O or indexing in a tick · custom PMR resource (5th mount arg) and trace sinks outlive derived sources · validation/copy/planning kernels are allocation-free; gathers and batch execution may block
- `failure`: operation, typed reason, offset (of the failing layer; raw sectors physical), optional record, expected/observed counts, native error, completed bytes · discard failed outputs · print enums with `hoshino::reflection::enum_name`

## 2. Profiles

| Reader | Coverage and limits |
|---|---|
| Disc | cooked .iso · single-track .cue · MODE1/2048, MODE1/2352, MODE2/2352 Form 1 · INDEX 01 = stored offset, synthetic pregap doesn't advance it · relative UTF-8 names inside the CUE dir · `{.sibling_track = true}` requires same dir · `open_lba`/`read_lba` (exact count)/`to_lba` for track-relative addresses |
| ISO 9660 | primary volume, 2,048-byte blocks, nested dirs, padding, ordered multi-extent · ASCII names and order preserved · case-folded, either separator · omitted version needs a unique match, trailing period optional |
| Archive | declared slots + optional names, unused slots omitted · extents validated on request · empty ranges, child catalogs · slot lookup checks generation/occupancy · `archive_lookup::hashed` (4th create arg) for indexed finds · bounded key and label indexes · `archive::required_bytes(capacity)` + label bytes |
| SYSTEM.CNF | BOOT2, legacy BOOT, VER, VMODE, unknown fields preserved · boot validation resolves cdrom0 through the mount |
| ELF32 | LE MIPS headers, program/section tables, names, symbols, address translation · offsets exclude memory-only zero fill · no execution or relocation |
| TIM2 | revision 4, 16/128-byte alignment, direct 16/24/32-bit, indexed 4/8-bit, CLUTs, GS fields, ≤ 7 levels · mip header short of level sizes exposes aggregate storage only |
| VAG | mono VAGp v2, v3, 0x20 · 48-byte BE header · 16-byte frames, 28 samples each · `markers(scratch≥16 B, stats?)` inclusive frame indices · header alone can't identify every stereo layout |
| GS storage | `gs::rgba8_from_psmct16` · `gs::csm1_index` · `gs::psmt8_swizzled(x,y,pitch)` (16x8 rows, 32-bit transfers) · `gs::expand_psmt8` → RGBA8 · size images from TEX0 sampling dims + padded transfer pitch |
| PSS | `mpeg2::demux(stream)` → video ES + private-stream-1 sound, needs program end code · `parse_sshd` validates SShd/SSbd PCM · `interleave_pcm` appends interleaved `int16` · load time, allocates |
| SPU2 ADPCM | `spu2::decode_frame(frame16, history)` → 28 `int16`, advances `history` · rejects short frames, predictor > 4, shift > 12, flag > 7 |
| Digest | streaming XXH3-128 · physical (BIN/ISO), logical (translated), file (no sector padding) |

- Unsupported: multi-track, interleaving, Mode 2 Form 2, multi-volume, Joliet names, UDF, CHD, CSO · containers return encoded ranges; no texture conversion or audio decoding

## 3. MPEG-2 Video

- `import norma.mpeg2;` · link `norma::mpeg2`

- ISO/IEC 13818-2 Main Profile ES: 4:2:0 frame pictures, interlaced/progressive, I/P/B, frame+field prediction, field DCT, both scans, linear/nonlinear quantiser, loaded matrices · field pictures, dual-prime, 4:2:2, > 1920x1152 → `unsupported_feature`
- `decoder::open(w,h)` reserves three frames · `feed(stream)` (bytes outlive use) · `next()` is `hot`, allocation-free, display order · picture valid until the next `next()` · `y`/`u`/`v` + strides · leading orphan B pictures skipped · malformed input fails with offset, never reads outside
- `to_rgba(pic, rgba)??`: BT.601 limited range, per-field chroma · bit-exact with FFmpeg (integer simple IDCT, IEEE 1180; skipped B macroblocks use frame vectors)
- Every AVX-512 kernel in `norma.mpeg2:kernels` has a scalar `ref_` twin compared bit for bit, visible to tests/bench via `friend module` · VLC tables built at compile time from Annex B lists (`norma.mpeg2:tables`)

## 4. Prepared Loading

- `iso9660::mount_indexed(d, {lookup_policy::hashed})` · 16-byte entries beside the record array · collisions verify names · `index_bytes()`, `hash_bytes()` (non-PMR)
- `fs.find(iso_path<"DATA/ATLAS.TM2;1">)??` · `fs.resolve(asset_set<"A","B">)??` → file ids, failing entry in `failure.record` · resolve again after remount
- `batch_reader::open()??` per worker (two plan banks, progress, scratch) · `prepare(fs, requests, staging_size, batch_policy::coalesced)??` with non-overlapping destinations · rejected prepare keeps the old plan · `execute(fs, plan, staging)` · on failure read `request` (ordinal, max unsigned if pre-execution), `logical_position`, `completed_bytes`, `completed_requests` before discarding
- Policies `request_order` (reference) · `lba_order` · `coalesced` · defaults 256 requests, 4,096 pieces, 256 KiB scratch, 1 MiB read cap · `merge_gap_bytes` enables gap merging (errors in merged gaps re-read individually) · `gather_sectors` ≤ 128 × 2,352 B · prefetch: mapped sources only, off by default, ≤ 32 MiB hint

## 5. Budgets

- `norma::limits` on open/parse: 16 GiB file · 64 KiB CUE/config · 4 KiB lines · depth 64 · 262,144 records/extents/slots · 16 MiB names · 64 MiB logical metadata · 4,096 pictures · 65,535 ELF slots · 256 MiB per expansion · ISO descriptor scan ≤ 256 sectors
- Logical budgets exclude allocator overhead, reserve slack, temporaries, OS pages · archive creation charges full reservation · indexed finds may degrade to linear on concentrated collisions; linear find is default

## 6. Tools & Reports

- `norma::report` / `norma.report` (re-exports `norma`): `fingerprint(disc, fs)??` (XXH3-128 of identifying sectors), `verify_path_tables(fs, policy)` (ignore/if present/require → copies checked), byte-ownership `coverage`, `report_text`/`report_command`/`disc_report` · titles inject archive readers at sections 09 and 10

| `norma_tool` command | Effect |
|---|---|
| `info` · `list <img> /` · `tree` · `stat <img> <path>` | volume and file metadata |
| `verify [--full] [--path-tables]` | structure + BOOT2 · `--full` streams every sector/file · `--path-tables` requires them · no ECC or authenticity |
| `hash --physical --expect <xxh128>` · `--logical` · `--file <path>` | `xxh128` = seed-zero digest, 32 lowercase hex, high word first · `--expect` any case |
| `inspect <file> --format auto` · `inspect-disc <img> <path> --format tim2 --json` | formats `auto`, `system-cnf`, `elf32`, `tim2`, `vag` · `--json` reflected records, non-ASCII escaped |
| `extract <img> <path> --output <new>` | sibling temp then rename · refuses existing files · keep output out of Git |
| `fingerprint --json` | metadata sample: bits 1/2/4 = descriptor/config/boot exe · not a content hash |
| `report <img> [--quick] --output <file> [--overwrite]` | full: sectors, hashes, containers, boot, ELF symbols · quick: directory/storage maps · 132 columns · partial runs exit nonzero |

- Exit: 0 ok · 1 I/O/missing path · 2 arguments · 3 unsupported profile · 4 malformed · 5 digest mismatch · 6 capacity · streams through 256 KiB · CLI logs via Doro to stderr

Build · test · bench: `norma`, `norma-tool`, `norma-tests`, `norma-bench`, `norma-verify` · `ctest --preset norma`
