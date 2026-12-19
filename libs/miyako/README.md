# miyako · compiled AI over reisa: FSM, behavior trees, utility, GOAP, scripts

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Bulk/swarm decisions | [1](#1-models) `compile_fsm` · `compile_bt` · `evaluate_utility` · `compile_goap` |
| Wiring into a reisa world | [2](#2-reisa-contract) `miyako::group` · `AiState` · `commit_transitions` |
| Rollback of AI state | [3](#3-rollback) `Sim::reconstruct` clears streams, `rewind()` fields |
| Paths, flow fields, spatial hash | [Ibuki](../ibuki/README.md#3-navigation) `GridPathfinder` · `FlowFieldGrid` · `ParallelFields` |
| Detour navmesh, moving obstacles | [Ibuki](../ibuki/README.md#4-navmesh-miyako_navmesh) `nav_mesh` · `nav_world` |
| Bosses, companions, cutscenes | [4](#4-low-count-content) `script<Capacity,Fuel>` · `content::hierarchy` · `miyako-content` |

## 1. Models

- Scripts and content · `import miyako;` · ECS models and flow steering · `import miyako.ecs;` · link `miyako::ecs`

| Model | Form → generated code |
|---|---|
| FSM | `StateMachine<State<"Name",Do<fn>,Transition<"To",pred>...>...>` → `compile_fsm<FSM,World,Group,Queue>!()`: exhaustive `match`, one system per state (`Schedule`), `commit_transitions`/`step_fused` · unknown target → compile error |
| Behavior tree | `BehaviorTree<Selector<Sequence<Condition<...>,Action<...>>...>>` → `compile_bt<...>!()`: conditions → `TriggerMask` (AVX-512 for `SimdCmp`), transitions → `match`, actions → systems · `ActionBindings` for action groups/tag migration · `Repeat`/`MemorySequence`/`Cooldown` memory in a generated component |
| Utility | `UtilityProfile<UtilityAction<Desire,CombineMode,Consideration<&T::field,curve,w>...>...>` scored 16 at a time · `score_utility!`/`evaluate_utility` with optional hysteresis · tail `n%16` rows in one masked block, no scalar copy |
| GOAP | `GoapDomain` solved entirely at compile time by `compile_goap<D>!()` → `match` (goal, world bits) → next action · `select_goap_states<World,&In::world,&In::goal>` system · `select_goap_states_traced` for traces |
| Shared emitters (`:codegen`) | callable reflection, term building, column access · `emit_state_table` · `emit_commit_transitions` with exit/enter hooks or tag migration + trace splice |

- Tree rules: one selected action · ≤ 32 distinct conditions · `Parallel` (both policies, nested too) rejected until its execution semantics are approved · `Inverter` only over `Condition`/`Inverter` · `BindAction<Name,Group,Fn,Tag>` without memory needs its state tag in `Group` · unreachable actions rejected with their flattened index
- Scheduled order: evaluate conditions + transitions → commit → run `Schedule` → commit action-generated transitions · check every result · `StatePartitionScratch<States,MaxN>::open()` before play, use partitions only after `partition_by_state` succeeds
- GOAP keeps state when no plan or goal already met · syncs current/next state, resets duration only on change
- `miyako::ZeroPaddingComponent<T>`: empty tags or gap-free trivially copyable numeric records · rejects inheritance, unions, pointers, member pointers, references (nested too)

## 2. Reisa Contract

- `miyako::group<Components...>` names a pass's components · generated queries touch only what each callable's signature names → disjoint writers share a wave
- Schema needs `AiState`, a transition event (`AiTransitionEvent`, `…4K`, `…256K` or `define_transition_queue`) and the `miyako::tick_dt` resource when `Schedule` runs
- Each stream reserves three dense buffers + one handle per world slot at open · one producer per entity decision · join before draining · `current()` = dense prefix · `commit_transitions` merges excess by index, checks generations, clears both stores · failed migration requires rollback · stateful BT actions drain again after acting
- AVX-512 kernels need `[[=reisa::soa{}]]` on what they read (static_assert names the missing one)
- Lambda predicates are TU-local: compile such models in a non-exported context (implementation unit, private fragment, plain TU) or use named functions
- Every choice draws from per-entity `AiRng` (`hoshino::rng`) · transitions commit sorted by target → identical order under parallel schedules · traces via `miyako::trace_ref` (`doro::trace<miyako::trace_event>()`), 64-bit ticks

## 3. Rollback

- `AiState`, the generated memory component and `AiRng` are ordinary replicated components · reisa.sunna restores only replicated components
- Before resimulating `Sim::reconstruct` must: clear `events<AiTransitionEvent…>()` · call `rewind()` on every `ParallelFields` · republish the `nav_world` generation the restored tick used (or replay obstacle edits from replicated state)

## 4. Low-Count Content

- `script<Capacity,Fuel>` + one 64-byte `script_cursor` per actor · load validated guards, jumps, calls, returns, waits, actions at a checkpoint · revision resets stale cursors · call depth ≤ 12, step stops on fuel exhaustion · replays pin the revision · `wait_condition`, `wait_event`, `yield`, `cancel`, `complete`
- `miyako-content <input> <output>`: `tree <id> <revision> <conditions> <actions>`, optional `condition`/`action` names, then rows `id kind first_child child_count arg` with contiguous forward children (errors cite the source line) · `content::asset::decode<N>(id,bytes)` → revision registry · stage migrations in disjoint scratch, commit at a checkpoint with the oldest retained tick · `execution<N>` in canonical side storage, snapshotted per actor · expression depth ≤ 32, default budget 128 · cooldown/timeout in ticks
- `content::hierarchy`: parent-first states from the root, transitions in tie order, larger priority wins per source · composite enters `initial` unless `history = true` (shallow) · persist the instance with history · `next.migrate(previous, instance)` remaps by stable id, incompatible ancestry rejected, final `true` restarts

```text
tree 1 1 64 1
condition visible 63
action approach 0
1 memory_sequence 1 2 0
2 condition 0 0 visible
3 action 0 0 approach
```

Build · test · bench: link `miyako::miyako` · `miyako-tests` (incl. 10,000-tick determinism, forced rollback, XOR-delta recovery), `miyako-bench`, `miyako-content` · `ctest --preset miyako` · `ctest --test-dir build/release -R '^reject\.miyako\.'`
