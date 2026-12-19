# madi · reflected test runner, assertions, benchmarks and allocation audits

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Write a test | [1](#1-tests) `[[=madi::Suite{...}]]` · `consteval { madi::build_runner(); }` |
| Assert, match, prove effects | [2](#2-assertions) `EXPECT!` · `EXPECT_MATCH!` · `EXPECT_EFFECTS!` |
| Rows, types, fixtures, timeouts, deaths | [3](#3-annotations) `cases` · `types` · `timeout` · `expect_fault` |
| CLI, isolation, sharding, exit codes | [4](#4-running--reporting) `--isolate` · `--jobs` · `--shard` |
| CI XML, custom reporter | [4](#4-running--reporting) `junit_reporter` · `reporter_protocol` |
| Time code, paired comparison | [5](#5-madibench) `measure` · `measure_pair` · `relative{}` |
| Zero-allocation proof | [6](#6-allocation-audits-madialloc) `madi::bench::count` |

## 1. Tests

- Annotated namespace-scope `void()` (incl. `noexcept`) in any suite module · import suite modules into one runner TU with `consteval { madi::build_runner(); }` · tests in that TU are found too
- Generator walks visible namespaces, checks signatures at the definition, sorts by suite and name · re-exported suites run once · duplicate names in a suite → compile error
- Tests run serially · join workers before returning · worker assertions go to a 4,096-record lock-free buffer, reported at the case boundary, overflow → `dropped_worker_assertions`
- Failing contracts (`pre`, `post`, `contract_assert`) in code under test → `LogTestContract` for the running case

```cpp
[[=madi::Suite{"Network", "Rollback packet"}]]
void rollback_packet() {
    std::variant<int, Snapshot> frame{Snapshot{128, 0}};
    madi::EXPECT_MATCH!(frame, {Snapshot: [auto tick, _]});
    madi::EXPECT!(std::get<Snapshot>(frame).tick == 128);
}
```

## 2. Assertions

| Macro | Behavior |
|---|---|
| `EXPECT!(expr)` | records and continues · top-level `==` `!=` `<` `<=` `>` `>=` decomposed: operands once, both printed · `&&`/`||` evaluated as written · pass = load + compare + branch |
| `REQUIRE!(expr)` | same, then returns · no exceptions · ill-formed outside `void` functions |
| `EXPECT_MATCH!(v, p)` · `REQUIRE_MATCH!` | passes when `match (v, case p)` holds, e.g. `{.error: std::errc::invalid_argument}` · prints pattern and value |
| `EXPECT_EFFECTS!(call, madi::forbid{...})` | compile time, call not evaluated · `madi::allocate`, `io`, `blocking` · `unknown` rejects opaque calls · `unbounded` rejects unknown-location accesses (P4395R3) |

- Failure-only printing via reflection: arithmetic, enumerator names, escaped strings, pointers, `optional`, `expected`, `variant`, smart pointers, ranges, tuple-likes, formattables, aggregates field by field (`Snapshot{tick=3, unused=4}`) · else `{?}`

## 3. Annotations

| Annotation | Effect |
|---|---|
| `Suite{}` · `Suite{"suite"}` · `Suite{"suite","name"}` | test · default suite = last module-name component (`mojo_tests.menus` → `menus`) |
| `tag{"slow"}` | `--tag`, `--exclude-tag`, CTest labels |
| `cases{std::array{...}}` | one case per row · tuples spread over parameters · named `add(1, 2, 3)` |
| `types{^^int, ^^float}` | on a template (annotations after the template header), one case per type `width<int>` · constraint failure → compile error |
| `constant` | `constexpr void()` test also runs at compile time; failure stops the build |
| `forbid{madi::allocate, ...}` | body proven free of these effects at compile time |
| `timeout{500}` | fails after 500 ms · runs in its own child |
| `expect_fault{0xC0000005}` · `expect_exit{3}` | passes only by dying that way · own child |

- Optional single parameter `F&` with default-constructible `F`, fresh per case · `[[=madi::shared]]` fixture built on first use, destroyed at end of run

## 4. Running & Reporting

| Option | Effect |
|---|---|
| `--list` · `--verbose` | `suite/name [tags]` per case · add start/end lines with µs |
| `--filter GLOB` · `--tag T` · `--exclude-tag T` | `*` `?`, `\` escapes, leading `-` excludes · repeatable |
| `--shuffle [--seed N]` · `--repeat N` | random order with reported seed · repeat selection |
| `--isolate` · `--isolate=each` · `--timeout MS` | child processes, a crash fails only that case · `each` = process per case · timeout implies isolation |
| `--jobs N` · `--shard I/N` | N children on disjoint shards · every Nth case from I |
| `--reporter NAME` · `--output PATH` · `--break` | compiled-in reporter · UTF-8 file path (`junit` default `madi-junit.xml`) · debugger break per failure |

- Log lines: `LogTestSummary` · `LogTestFail` + `LogTestValues`/`LogTestMatch` · escaping exception → `LogTestCrash`, next case · isolated deaths → `LogTestFault`/`LogTestTimeout`/`LogTestDeath` + `LogTestTotals`
- Exit: 0 pass · 1 test failure · 2 startup, CLI, reporter or isolation failure (incl. `junit` with `--isolate`/`--jobs`/`--timeout`) · native fault status when it crashes without `--isolate`
- `consteval { madi::build_runner({.reporters = {^^madi::stderr_reporter, ^^madi::junit_reporter}}); }` · first = default · default writes stderr via `WriteFile` from a 64 KiB static buffer
- Reporter = class with `static constexpr std::string_view name` + six `madi::reporter_protocol` operations, no virtuals · `static constexpr bool every_case = true` also receives passing `case_ended` with elapsed time
- `junit`: one `<testsuite>` per suite · `<failure>` per assertion with location and values · exception/fault/timeout → `<error>` · written once at end · own-child cases still report into the file

## 5. madi.bench

- TSC timing (`lfence; rdtsc` / `rdtscp; lfence`), calibrated read overhead subtracted, quantum reported · median, MAD, min, mean, p5/p95, max, Tukey outliers, bootstrap CI · `measure` returns `madi::bench::result<sample>`

| Call | Semantics |
|---|---|
| `measure(fn)` | `adaptive{}`: calibrate calls until an epoch ≥ `min_time` (1 ms), `warmup` 1, `epochs` 15 · `target_rel_mad>0` adds epochs until MAD/median hits it or `max_time` (1 s) |
| `measure(fn, fixed{n})` · `measure(fn, s, batch, reset)` | exactly n calls between one clock pair · 3rd arg divides by ops per call · `reset()` untimed before each epoch |
| `measure_pair(base, subject)` | interleaved epochs, ratio with interval |
| `do_not_optimize!(x)` · `clobber!()` | keep value observable · compiler memory barrier · both effect-free for `forbid{}` |

| Annotation | Effect |
|---|---|
| `Benchmark{"group","name"}` | case `group/name` · bad declarations rejected where written |
| fixture `F&` | built/destroyed untimed · `F::reset()` untimed per epoch |
| `cases{std::array{std::tuple{...}}}` · `types{^^T...}` | `group/name(1, 3)` · `group/name<float>` |
| `throughput{.items,.bytes}` · `relative{"group/base"}` | items/s, B/s · interleaved with base, ratio + 95% interval |
| `tag{"x"}` · `forbid{allocate, ...}` | selection · compile-time effect proof |

- `consteval { madi::bench::build_runner(); }` once after cases and imports · `runner{.reporters, .commands}` · command `{"--inspect", ^^tool}` with `int(int,char**)` or `int()` runs before built-in options · discovery from the global namespace, re-exports once
- Options (`--help` is generated): `--list` `--case` `--filter` `--tag` `--exclude-tag` (same matcher as tests, `madi::engine::selects`) · `--repeat` `--iterations` `--epochs` `--min-time` `--max-time` `--warmup` `--target-mad %` `--clock tsc|qpc` `--cpu N` · `--reporter console|csv` `--output`
- `--counters`: allocations, context switches, thread cycles over measured epochs + resets only → steady state reads 0 allocations
- `--save-baseline PATH` / `--baseline PATH`: checksummed `hoshino::envelope` read in place · regression = disjoint CIs and > 3% slower · `--profile NAME ITERATIONS` runs on a worker and prints thread id + QPC interval
- Exit: 0 ok · 1 baseline regression · 2 usage/infrastructure error or failed case

## 6. Allocation Audits (`madi::alloc`)

- Wraps `malloc`/`calloc`/`realloc`/`free`/`_aligned_*` at link time and replaces global `new`/`delete` · five instructions per call
- `auto c = madi::bench::count([] { for (int t = 0; t < 60; ++t) world.tick(); }); madi::EXPECT!(c && c->allocations == 0);` · `madi::bench::scope` with `start()`/`stop()`
- Tests and benches only: throwing `new` calls `std::terminate()` on OOM · `nothrow` returns null · never link into a game

## 7. Engine & Build

- `madi:common` annotations · `madi:engine` is shared by tests and bench: namespace walk, `types{}`/row expansion, ordering with re-export dedup (packed 16-byte prefixes, full strings break ties, presorted input skips sorting), reporter factory table, `--filter`/`--tag` selection
- `madi_discover_tests(target PREFIX "engine." LABEL engine)` · `madi_discover_benchmarks(target PREFIX p)` registers `--case NAME --iterations 1` per case · link `madi::madi` / `madi::bench`
- Default constexpr budget 33,554,432 ops · measure big runners with `-fcompile-cost-report=8` · rebuild modules after each compiler upgrade
- Release tests check the timed loop's machine code · `reject.madi.*` cover declarations that must not compile

Build · test · bench: `madi-tests`, `madi-bench` · `ctest --preset madi`
