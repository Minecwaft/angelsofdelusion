# reisa · compile-time ECS with rollback hashing, schedules and Sunna replication

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Declare a world, spawn, iterate | [1](#1-world--storage) `world<schema<Ts...>>` · `query<write<A>,read<B>>().each_chunk` |
| Choose layout or backend | [1](#1-world--storage) `[[=reisa::soa{}]]` · `cold` · `sparse_set` · `explain_layout<T>()` |
| Systems, waves, executor | [2](#2-schedule--work) `reisa::systems<...>` · `Schedule::advice` · `par_each_chunk` |
| Hash, delta, save, restore | [3](#3-rollback--local-state) XXH3-128 · "RSNP" r3 · `restore_mode::replace` |
| Co-op/online image | [4](#4-authoritative-images-reisasunna) `replicated_game<...>` · `Sim::reconstruct` |
| Dirty sets, bulk spawn, async jobs | [2](#2-schedule--work) `dirty_queue` · `spawn_bulk` · `async_executor` |
| Sectors, undo, turns, projections | [5](#5-bounded-cross-system-work) `sector_image` · `undo_log` · `world_turns` |

## 1. World & Storage

| Piece | Rule |
|---|---|
| `reisa::world<reisa::schema<Components...>>` | all components known at compile time · opt-in runtime tier `w.dynamic()` (table or sparse_set, any layout, tracking, command buffers) |
| `table` | archetype chunks in aos (default), soa or aosoa · `[[=reisa::cold{}]]` fields split from hot rows · 2 MiB large pages by default |
| `sparse_set` · `group<Ts...>` · `rare` · bitset · `fragmenting` | per-component storage, inferred or annotated · custom via `storage_backend` concept |
| resources · event streams · relations | exclusive hierarchies and many-to-many pairs |
| Queries | `read` `write` `with` `without` `optional` `changed` `added` `up<R,T>` · `with_target<R>(t)` · cached per world · chunk loops auto-vectorize · empty tags only through `with<Tag>`/`without<Tag>` |

- `World::open({.capacity = 1u << 16})` commits query match lists and tag bitsets · tables may reserve address space and commit on demand · zero heap in the tick checked per system by effects, measured by madi.bench
- Errors `std::expected<T, reisa::error>` · structural ops incl. `clear()` return results · queue edits while iterating · public storage inspection is read-only; write through the world or a writable query
- `reisa::mask_scratch::open()` once per concurrent or nested masked iterator (72 KiB each) · `query.each_chunk_masked(*workspace, cb)` · span lives through the callback

## 2. Schedule & Work

- Systems are free functions · access inferred from effect summaries and checked against parameters · waves computed at compile time · command buffers apply deterministically · listing `reisa::systems<...>` in the schema feeds storage inference · workers placed with Windows CPU sets
- `Schedule::advice` as data · `consteval { Schedule::warn_layout(); }` → `reisa-layout` warnings · widened summary needs `[[=reisa::allow_widened{}]]`
- Parallel producer takes an executor + `command_set<W>&` with ≥ `max(Plan::widest, ex.concurrency())` buffers · `q.par_each_chunk(ex,cmds,fn)` gives each lane a private buffer over contiguous chunk ordinals · one shared buffer is rejected
- `dirty_queue::open(world slot capacity)` · one writer marks live handles, drains ascending slot order before snapshots, no marks inside the drain callback · crossover 25% · `queue.drain_bulk<Position>(world, reisa::order_independent{}, update)` uses a dense query on untracked AoS above the crossover, else per-entity patches · stale handles skipped · discard marks on rollback
- `spawn_bulk(pending handles, equal-length columns)` preflights command space, records in row order · resolve after the normal drain · capacity can still fail at playback
- Synchronous callers help execute and spin on join · check `hoshino::executor::open`/`hoshino::async_executor::start` · `async_executor` for independent jobs with private scratch: poll once at the deadline, deterministic local fallback, invalidate on rewind
- Indexed events: one writer per slot, producers joined before draining, newest full handle wins · failed callback leaves its item and the rest pending; retry skips committed items

## 3. Rollback & Local State

- XXH3-128 state hash identical to Sunna's, depends only on state · XOR deltas · save/restore · rollback ring · 10,000 ticks hash-equal on 1, 4 and 8 workers
- Local snapshot = unchecked `hoshino::envelope` "RSNP" revision 3, process-local, no checksum · restore only into a quiescent world of the same schema/config · validates progressively → discard destination on failure · lookup by qualified type name
- Differential restore stamps only values that differ · `restore_mode::replace` stamps all · authority never restores, stamps neither · `replica_restore_stats` counts examined, writes, unchanged, inserts, removals (`tests/sunna.cppm`: 67 → 0 → 67)
- `changed<T>`/`added<T>` and cursors are local, never decide sim results · inside `Sim::step` use full queries or a replicated revision vs a replicated cursor · cursors advance after execution · a wave shares one stamp until join
- Diagnose systems through the world's `trace_ref` (`World::open({.trace = ...})`), not `doro::LOG!` (text + clock, repeats on resimulation)

## 4. Authoritative Images (`reisa.sunna`)

- `reisa::replicated_game<World, Sim, reisa::local_only<Sprite>, reisa::reconstructed<Grid>>` → `sunna::game` · `[[=reisa::replicated{}]]` components travel in the generated image · every static component has exactly one role (compile-checked) · `Sim::disclosure = sunna::input_disclosure::shared` for whole-world replay
- Replicate every independent input to the next tick (AI memory, timers, RNG, stable relation endpoints) as table/sparse components · a designated entity may carry globals · local data (interpolation) never affects sim · never rely on table order for ties or slot reuse
- `static reisa::result<void> Sim::reconstruct(World&, sunna::tick image_tick) noexcept` clears and rebuilds derived state from replicated fields + tick, also on zero-step corrections · relations, resources, events local or reconstructed · runtime components, change history, cache order outside the image · drain queues before capture · else use a full local snapshot
- Open at declared capacity · check `game::bind(world)` · size peers with [Sunna's budget](../sunna/README.md#5-sizing--storage) · check `session.status()` after every update · failed load/rebuild/step ends the session; treat the world as scratch · binding outlives the session · schema change → new protocol or title fingerprint
- Authority validates its first image then advances in place · mutable `state()` re-enables restoration · deep corrections: `sunna::client_session<Game,Host,Game::staged_replay>` with `{scratch}` as `open`'s last argument, two identical worlds reserved, read `current().world` after each correction

## 5. Bounded Cross-System Work

| Type | Rule |
|---|---|
| pair adjacency | dense edge order per endpoint · spans invalid after any mutation · `pair_payloads<T>` local column: detach before recycling an endpoint, stale generation → `entity_dead` |
| `cold_pool<T,N>` | variable-length local arrays · release at loader barriers · old generations fail lookup · not hashed |
| `sector_image` | `hoshino::envelope<"RSEC",Version>` + width, count, RNG word, tagged rows, XXH3-128 trailer · `import reisa.persistence;` · reject legacy headers · keep `Version` for compatible additions · loader scratch sized for the largest file incl. unknown fields · handoff takes sorted unique UIDs, validates both zones first · prepared `sector` holds 16 B/entity inline: keep `Capacity` to a few thousand |
| `undo_log<Delta>` | inverse command data · check capacity before committing |
| `world_turns<W,Sim,Seats,Window>` | noncopyable worlds · full canonical seat array · deterministic `Sim::advance` · window 0 = lockstep · only the authority confirms · discard on restore failure |
| projection policy | optional `priority(world,peer,entity)`, `period(...)` · larger wins, handle breaks ties · bindings bypass throttling · check `truncated()` per publication |

```cpp
using World = reisa::world<reisa::schema<Position, Velocity>>;
auto w = World::open({.capacity = 1u << 16});
(void)w->spawn(Position{0, 0}, Velocity{1, 2});
w->query<reisa::write<Position>, reisa::read<Velocity>>().each_chunk([](auto p, auto v, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) { p.x[i] += v.x[i]; p.y[i] += v.y[i]; }
});
```

Build · test · bench: link `reisa::reisa` · `reisa-tests`, `reisa-bench` · `ctest --preset reisa`
