import std;
import reisa;
import hoshino;
import miyako.ecs;
import madi.bench;
import miyako_bench.workloads;
import miyako_bench.planning;
import miyako_bench.scaling;
import miyako_bench.goap_8;
import miyako_bench.goap_32;
import miyako_bench.goap_128;

namespace miyako::bench_suite {
using namespace miyako::bench::workloads;

// Pure C++29 FSM (the same three behaviours as the BT). It lives here rather than in workloads.cppm:
// its lambda transitions are TU-local, so a module interface cannot export the generated code.
inline void fsm_flee(Transform& t, float dt) noexcept { t.x -= 4.0f * dt; }
inline void fsm_melee(Transform& t, float dt) noexcept { t.y += 2.0f * dt; }
inline void fsm_wander(Transform& t, float dt) noexcept { t.x += 1.0f * dt; }

using BenchFsm = miyako::StateMachine<
    miyako::State<"Flee",
        miyako::Do<fsm_flee>,
        miyako::Transition<"MeleeStrike", [](const Health& h, const Perception& p) { return h.current >= 10.0f && p.distance < 2.5f; }>,
        miyako::Transition<"Wander", [](const Health& h, const Perception& p) { return h.current >= 10.0f && p.distance >= 2.5f; }>
    >,
    miyako::State<"MeleeStrike",
        miyako::Do<fsm_melee>,
        miyako::Transition<"Flee", [](const Health& h) { return h.current < 10.0f; }>,
        miyako::Transition<"Wander", [](const Perception& p) { return p.distance >= 2.5f; }>
    >,
    miyako::State<"Wander",
        miyako::Do<fsm_wander>,
        miyako::Transition<"Flee", [](const Health& h) { return h.current < 10.0f; }>,
        miyako::Transition<"MeleeStrike", [](const Perception& p) { return p.distance < 2.5f; }>
    >
>;

namespace compiled_fsm {
    miyako::compile_fsm<BenchFsm, BenchWorld, BenchGroup, miyako::AiTransitionEvent>!();
}

[[=madi::bench::Benchmark{"bt", "01_miyako_decide_avx512_64k"}]]
void bench_miyako_decide_avx512() {
    static auto w = make_bt_world(true);
    compiled_bt::decide_avx512(w);
    const double checksum = checksum_next_state(w);
    madi::bench::do_not_optimize!(checksum);
}

[[=madi::bench::Benchmark{"bt", "02_miyako_eval_transitions_avx512_64k"}]]
void bench_miyako_eval_transitions_avx512() {
    static auto w = make_bt_world(true);
    compiled_bt::eval_transitions_avx512(w);
    const double checksum = checksum_next_state(w);
    madi::bench::do_not_optimize!(checksum);
}

[[=madi::bench::Benchmark{"bt", "03_miyako_3phase_full_64k"}]]
void bench_miyako_3phase_full() {
    static auto w = make_bt_world(true);
    compiled_bt::decide_avx512(w);
    if (!compiled_bt::commit_transitions(w)) std::terminate();
    apply_branchless_actions(w, kDt);
    const double checksum = checksum_bt_step(w);
    madi::bench::do_not_optimize!(checksum);
}

[[=madi::bench::Benchmark{"bt", "04_miyako_schedule_parallel_64k"}]]
void bench_miyako_schedule() {
    static auto w = make_par_world();
    static auto exec = std::move(*hoshino::executor::open({.workers = 4}));
    static auto cmds = std::move(*reisa::command_set<ParWorld>::open({.workers = compiled_par::Schedule::widest}));
    compiled_par::eval_conditions(w);
    compiled_par::eval_transitions(w);
    if (!compiled_par::commit_transitions(w)) std::terminate();
    (void)compiled_par::Schedule::run(w, *exec, cmds);
    const double checksum = checksum_parallel_actions(w);
    madi::bench::do_not_optimize!(checksum);
}

[[=madi::bench::Benchmark{"utility", "01_miyako_avx512_64k"}]]
void bench_util_avx512() {
    static auto w = make_util_world();
    miyako::evaluate_utility<UtilGroup, CombatUtility, void>(w);
    const double checksum = checksum_utility(w);
    madi::bench::do_not_optimize!(checksum);
}

// A small group: one full block and a 7-row tail, where the tail dominates.
[[=madi::bench::Benchmark{"utility", "02_miyako_avx512_23"}]]
void bench_util_small() {
    static auto w = make_util_world(true, 23);
    miyako::evaluate_utility<UtilGroup, CombatUtility, void>(w);
    const double checksum = checksum_utility(w);
    madi::bench::do_not_optimize!(checksum);
}

[[=madi::bench::Benchmark{"fsm", "01_miyako_fsm_fused_64k"}]]
void bench_fsm_miyako() {
    static auto w = [] {
        auto r = make_bt_world(false);
        if (!compiled_fsm::step_fused(r, kDt)) std::terminate();
        return r;
    }();
    if (!compiled_fsm::step_fused(w, kDt)) std::terminate();
    const double checksum = checksum_bt_step(w);
    madi::bench::do_not_optimize!(checksum);
}

[[=madi::bench::Benchmark{"telemetry", "01_miyako_trace_ref_ring_4096"}]]
void bench_tel_ring() {
    static auto sink = std::make_unique<ring_sink>();
    const auto trace = miyako::trace_ref::bind(*sink);
    for (std::uint32_t i = 0; i < 4096u; ++i) {
        miyako::record_decision_trace(trace, reisa::entity::make(i, 1u), 1u, 0u, 1u,
                                      miyako::TransitionReason::condition, 1u, 0.75f);
    }
    madi::bench::do_not_optimize!(sink->total);
}

[[=madi::bench::Benchmark{"spatial", "01_miyako_slab_spatial_hash_16k"}]]
void bench_spatial_miyako() {
    static auto grid = std::move(*SpatialGrid::open(4.0f));
    static const auto pts = spatial_points();
    grid.clear();
    for (std::size_t i = 0; i < spatial_count; ++i)
        (void)grid.insert(reisa::entity::make(static_cast<std::uint32_t>(i), 1u), pts.xs[i], pts.ys[i]);
    std::uint64_t hits = 0;
    for (std::size_t q = 0; q < spatial_count; q += 16u)
        if (!grid.query_radius(pts.xs[q], pts.ys[q], 4.0f, [&](reisa::entity, float, float, float) { ++hits; })) std::terminate();
    madi::bench::do_not_optimize!(hits);
}

namespace {
struct spatial_fixture {
    SpatialGrid grid = std::move(*SpatialGrid::open(4.0f));
    SpatialPoints pts = spatial_points();

    void rebuild() {
        grid.clear();
        for (unsigned i = 0; i < spatial_count; ++i)
            if (!grid.insert(reisa::entity::make(i, 1), pts.xs[i], pts.ys[i])) std::terminate();
    }
    spatial_fixture() { rebuild(); }
};
}

[[=madi::bench::Benchmark{"spatial", "03_build_16k"}]]
void bench_spatial_build() {
    static spatial_fixture f;
    f.rebuild();
    madi::bench::do_not_optimize!(&f.grid);
}

[[=madi::bench::Benchmark{"spatial", "04_query_16k"}]]
void bench_spatial_query() {
    static spatial_fixture f;
    auto& grid = f.grid;
    const auto& pts = f.pts;
    unsigned hits = 0;
    for (unsigned q = 0; q < spatial_count; q += 16)
        if (!grid.query_radius(pts.xs[q], pts.ys[q], 4.0f, [&](reisa::entity, float, float, float) { ++hits; })) std::terminate();
    if (hits != 51068) std::terminate();
    madi::bench::do_not_optimize!(hits);
}


}

consteval { madi::bench::build_runner({.commands = {{"--footprint", ^^miyako::scaling::footprint}}}); }
