# sunna · host-authoritative transport, sessions, prediction, streams and RPCs

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Pick a network model | [1](#1-models--choosing) genre table · offline / rollback / lockstep / streams |
| Commands, chat, menus, transactions | [2](#2-rpcs--streams) `[[=sunna::rpc]]` · `send_` · `command_queue` · `request_cursor` |
| Movement and visible state | [2](#2-rpcs--streams) `stream_policy` · `stream_sender` · `send_public_batches` |
| What goes in the snapshot | [3](#3-replicated-state) `[[=sunna::replicated]]` · `local` · `replicated_layout` |
| Prediction, rollback, inputs | [4](#4-prediction--input) `disclosure` · `continue_input` · `reconciliation::exact` |
| Sizing queues, pools, engines | [5](#5-sizing--storage) `host_config_for<game>` · `budget_for` · `transport_pool_config` |
| Single-player | [6](#6-hosts-endpoints--nat) `host<null_endpoint>` · `offline_host_config` |
| Internet play, NAT, relay | [6](#6-hosts-endpoints--nat) `nat::dual_stack` · `puncher` · `pair_relay` |
| Deterministic network tests | [7](#7-testing--proofs) `memory_bus` |

## 1. Models & Choosing

- Transport: reliable/unreliable/sequenced channels · fragmentation · NewReno congestion control with pacing (one backoff per timeout, older datagrams keep earlier deadlines) · Registered I/O with segmented sends
- Handshake stateless, AES-CMAC cookies · optional AES-128-GCM sealing over P-256: key = AES-128-CMAC extract (client salt, both tags, SP 800-56C r2) + SP 800-108 r1 counter mode, label `sunna v9`, client then server public key · first 128 bits client→server · protocol v9 only, upgrade both ends together
- Opening a host starts no prediction, replay or hashing · titles compose RPCs and streams on separate channels and choose writer, recipients, payload

| Genre | Client sends | Authority sends | Prediction |
|---|---|---|---|
| Fighting | logical controls | confirmed inputs, corrections | rollback |
| FPS · third-person · survival | movement/aim intent, actions | relevant state, transforms, combat | local |
| MMORPG · action MMO · MOBA | intent/reports, abilities | visible world, units, combat | selective |
| Racing | steering, throttle, brake | vehicle state, corrections | local vehicle |
| RTS | unit orders | confirmed commands or state | lockstep or selective |
| Co-op farming · turn-based | interactions · decisions | objects, private inventory · results | optional · none |
| Physics platformer | logical controls | state corrections | prediction + reconciliation |

- Mixed encounters: predict local movement, interpolate remote transforms, stream bosses · timestamped abilities, server-published damage · private ordered inventory stream · reliable transactions and chat · disposable cosmetic events · visibility entry = full baseline, exit = invalidation

## 2. RPCs & Streams

- `[[=sunna::rpc]]` handlers get generated typed `send_` senders + dispatcher · explicit delivery per RPC · ordered RPCs for commands, drained from a bounded `command_queue` at a chosen tick (overflow handled explicitly) · chat/menus dispatch immediately · transport ack ≠ application success: persist a `request_cursor` with transaction state, retry until confirmed
- `var_bytes<Max>` writes a two-byte length + used bytes, receiver checks exact size · `bulk_transfer<Chunk>`: one reliable ordered lane per transfer, stable source, distinct ids, failed send keeps offset, a nonempty received span passed the digest · size packets incl. 24-byte bulk header
- `stream_policy<When,How,Keep,Period,Compare,Zero>` + `[[=policy::route(channel)]]` · direct, every tick, periodic, changed, requested · `publish` when evaluating · explicit marks or canonical byte compare · `zero_policy::exact` default, `equivalent` ignores ±0 in comparison only · required finals reliable, replaceable refreshes repeated, disposable marked transient · `peer_stats::messages_sent` counts accepted logical sends
- One `stream_sender` per recipient × stream × entity/group, one handler per stream · bind generations on creation, retire on removal, full update on entry, reset both ends on reconnect · receiver rejects stale sequences per key · `peer_set`, `stream_history` bound membership and samples · title owns visibility and interpolation
- `send_public_batches(pending, send)` per recipient: unreliable, 1,024-byte default = 32 × 32-byte records, smaller third arg for tighter framing · failure leaves the failed batch in the span · private/durable traffic stays separate
- `owner_prediction<Model,Window>` for one owned generation on a private projection · `stream_history::interpolate(tick, blend)` → two samples + fractional tick, nearest held outside history
- Client-reported movement: `send_report(movement_report{proposed, time})`, player resolved from the connection, server accepts reachable next-tick transforms · publish via generation-aware `movement_update` + `send_position`

## 3. Replicated State

- Only `[[=sunna::replicated]]` fields enter `replicated_layout<State>` (`fields`, merged `runs`) · inside opted-in records `local` excludes members/bases · synthesized `__reserved_OFFSET` gaps excluded automatically · `baseline_xor{word}` transforms 32-bit words · `[[=sunna::base_only{^^Board}]]` selects a direct base · `verbatim{}` keeps the whole record offline · pure `void State::after_restore() noexcept` rebuilds derived state after loads
- Sent as AVX-512 XOR deltas · every replicated field is visible to all session peers → recipient-specific data goes on authorized streams
- `fingerprint_of<T...>`: names (length-prefixed), member order/offsets, representation, enumerators, extents incl. `std::array<T,0>` into incremental FNV-1a · carried in the handshake · RPC opcodes and durable field ids use independent inputs
- Sequenced deltas supersede unsent predecessors (`superseded_snapshots`) · full baselines and oversize corrections reliable unordered · `static unsigned baseline(const state&) noexcept` change forces a new full baseline · `server.edit_state(fn)` for one-shot mutation; mutable `state()` forces restoration from then on

## 4. Prediction & Input

- `reconciler<Row,Capacity>` · confirmed base + pending suffix · value replay for owner prediction and turns · fallible snapshot replay for Reisa

- `static constexpr auto disclosure`: `shared` (every slot's logical input in confirmed snapshots; Reisa whole-world bridge, staged replay) or `owner_only` (intent to authority; client supplies pure `Game::predict(state&, const input&, unsigned slot, sunna::tick) noexcept`) · both fingerprints = `session_fingerprint<Game>()` or `session_fingerprint<Game>(protocol::fingerprint)` + `Session::open<protocol::fingerprint>(...)`
- Keep physical controls, device assignments, bindings, cameras out of gameplay packets · no side effects in `step` (rollback repeats them): emit from confirmed ticks or presentation
- `client_session::update_with_inputs(lookup(tick, usec?))` · `server_session::update_with_inputs(lookup(slot, tick, usec?))` · packets immutable · re-predicting a tick reads history
- Impulse games: pure idempotent `G::continue_input(previous) noexcept` → held-only (keep absolute axes, clear deltas/taps) + nonzero `G::input_contract` · optional `G::valid_input` checks a whole batch first · first accepted packet seals each future tick
- Tagged input: `G::input_bytes(tag)`, `input_bytes(const input&)`, `normal_bytes`, distinct contract id · optional codec anchored on the prior input · largest tier ≤ `single_input_limit` · oversized shared snapshots disclose continuation inputs
- `prediction_window`: startup and large clock corrections reserve one slot for the baseline-acknowledging input · lost first ack → stored batch resent at most once per tick interval · early timestamps clamp to zero
- No gameplay digest by default · `hash_at(t)`, `prediction_diagnostics`, `G::verify_snapshots = true` (16-byte XXH3 trailer) detect divergence but never justify skipping replay
- `G::replay_elision_safe = true` + `reconciliation::exact` + `cfg.comparison_budget = budget_for<G>(cfg).comparison_bytes` reuses predictions on byte-equal image + inputs, same slot, continuous window · deep Reisa corrections: staged replay
- Presentation thread: publish `client.interval()` with the states after each update, refresh when either tick changes, `interval.alpha(now)` on the same clock · `copy_prediction(t, out)` for `server_tick()..current_tick()` (exact clients)
- Pure step may return `void` or `std::expected<void,E>` · failure stops the session, `status()` keeps the error · corrections stage image, predecessor and hashes until replay succeeds · optional pure `restore(state&, tick)` for externally mirrored state

## 5. Sizing & Storage

- `host_config_for<game>(cfg, base)` raises message size, reliable window, unreliable queue (never lowers `base`), grows the shared `pool`, sets the fingerprint, checks both roles
- By hand: `budget_for<game>(cfg)` → `message_bytes()` ≤ `max_fragments × max_fragment_payload` · `queue_bytes()` · `plan_frames(reliable_unordered, snapshot_bytes).count ≤ max_in_flight` · `history_bytes` covers state history only · watch `stats().send_errors`
- `host_config::engine_budget` caps connections incl. handshakes (0 = one per slot) · engines allocated at startup (`allocation_failed`), admission never allocates · `peer::create(config)` standalone
- `transport_pool_config` shares bounded payload blocks · budget queues in multiples of `peer.unreliable_queue_bytes` · per-peer frame limit fits the largest reliable message · retry on backpressure · `memory()` = requested storage, excludes allocator/endpoint/OS
- 80-byte header acknowledges 512 packets · sealed replay window 512 packet numbers · only single-frame deltas travel sequenced · baselines repeat only after app ack or expiry

## 6. Hosts, Endpoints & NAT

- Single-player: `host<null_endpoint>` with `offline_host_config<game>(cfg)` + `server_session` + `attach_local_player()` = same loop as Host & Play · large worlds `open_with(host, cfg, game::fill(world))`
- `session_config::manual_admission` → authorize on a side channel, then `server.admit(peer, slot)` · `local_ipv6(port)` picks a global or ULA address
- Network I/O behind `datagram_endpoint` · `nat::dual_stack`: one RIO socket per family, IPv4 rendezvous records consumed by its puncher (Mojo: `sunna::host<sunna::nat::dual_stack, aes128_gcm>`)
- `nat::puncher` (RNDV): `resolve_ipv4` on a setup worker · `lan_ipv4(port)` · application-generated lookup value, never the admission ticket · `start_host`/`start_join(..., host_ipv4, now)` · `tick` + `on_packet` each poll on the gameplay socket · on `phase::connected` connect to `peer_endpoint()`, keep demultiplexing for the 1 s ack grace · the app still authenticates and admits
- `pair_relay<E>` forwards only between two provisioned addresses · `service(budget)` on its owner · matchmaking registers and releases pairs · no address discovery
- `allow_migration` (sealed only): new address probed by sealed echo, old stays active until confirmed, triggering packet withheld

```cpp
sunna::nat::dual_stack io;
io.open6(sunna::address::any_v6(port))??;
io.open4({.name{L"rendezvous.example"}, .port = 50001}, port)??;
io.punch.start_host(*io.v4, io.service_address, io.lan, lookup, sunna::now());
```

## 7. Testing & Proofs

- Effects prove `step` pure and peer processing `hot` · `flush` may do endpoint I/O, nothing else · sealed setup (CNG) may allocate, checked apart from the connected path · keep setup out of the sim step · nothing allocates after `open()`
- `memory_bus`: seeded loss, bursts, latency, jitter, reordering, duplication, bandwidth, partitions, all in RAM · fixtures: `tests/streams.cppm` (co-op senders, dedup, private inventory), `tests/movement.cppm`, `tests/models.cppm`, `tests/session.cppm`
- Traces through `hoshino::trace_ref<sunna::trace_event>` (`doro::trace<sunna::trace_event>()`)

Build · test · bench: link `sunna::sunna` · `sunna-tests`, `sunna-bench`, `sunna-movement` · `ctest --preset sunna` · `ctest --preset sunna-socket` (sockets, explicit only)
