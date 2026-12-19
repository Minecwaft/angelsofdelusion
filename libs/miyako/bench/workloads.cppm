export module miyako_bench.workloads;
export import std;
import ibuki;
export import reisa;
export import miyako.ecs;

export namespace miyako::bench::workloads {

// SplitMix64 stimulus per agent: about 20% dying (<10), 25% in melee (<2.5), 55% wandering.
inline void sample_agent_inputs(std::size_t idx, std::uint32_t seed, float &health, float &distance,
                                float &health_pct, float &dist_norm, float &ammo_pct, float &threat) noexcept {
    std::uint64_t x = std::uint64_t(idx) * 0x9E3779B97F4A7C15ULL ^ std::uint64_t(seed) * 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 30; x *= 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 27; x *= 0x94D049BB133111EBULL;
    x ^= x >> 31;
    auto unit = [x](unsigned shift) { return float((x >> shift) & 0xFFFFu) / 65535.0f; };
    health_pct = unit(0); health = health_pct * 50.0f;
    dist_norm = unit(16); distance = dist_norm * 10.0f;
    ammo_pct = unit(32); threat = unit(48);
}

inline constexpr std::size_t N = 65536u;
inline constexpr std::uint32_t kSeed = 1337u;
inline constexpr float kDt = 1.0f / 60.0f;

// soa throughout: the AVX-512 kernels load whole columns.
struct [[=reisa::soa{}]] Health {
    float current{100.0f};
    float max{100.0f};
};

struct [[=reisa::soa{}]] Perception {
    float distance{10.0f};
    float aggro{0.0f};
};

struct [[=reisa::soa{}]] Transform {
    float x{};
    float y{};
};

inline void bt_flee_fn(Transform& t, float dt) noexcept { t.x -= 4.0f * dt; }
inline void bt_melee_fn(Transform& t, float dt) noexcept { t.y += 2.0f * dt; }
inline void bt_wander_fn(Transform& t, float dt) noexcept { t.x += 1.0f * dt; }

using BenchBrain = miyako::BehaviorTree<
    miyako::Selector<
        miyako::Sequence<
            miyako::Condition<"IsDying", miyako::lt<&Health::current, 10.0f>>,
            miyako::Action<"Flee", bt_flee_fn>
        >,
        miyako::Sequence<
            miyako::Condition<"InMelee", miyako::lt<&Perception::distance, 2.5f>>,
            miyako::Action<"MeleeStrike", bt_melee_fn>
        >,
        miyako::Action<"Wander", bt_wander_fn>
    >
>;

using BenchGroup = miyako::group<miyako::AiState, miyako::TriggerMask, Health, Perception, Transform>;
using BenchWorld = reisa::world<reisa::schema<reisa::capacity<N>, miyako::AiState, miyako::TriggerMask, Health,
                                              Perception, Transform, miyako::AiTransitionEvent, miyako::tick_dt>>;

namespace compiled_bt {
    miyako::compile_bt<BenchBrain, BenchWorld, BenchGroup, miyako::ActionBindings<>, miyako::AiTransitionEvent>!();
}

// Disjoint action groups, so the per-action systems share one parallel wave.
struct FleeTag {};
struct MeleeTag {};
struct WanderTag {};
struct FleeVel { float dx{}; };
struct MeleeStat { float dy{}; };
struct WanderVel { float dx{}; };

inline void flee_disjoint(FleeVel& f, float dt) noexcept { f.dx -= 4.0f * dt; }
inline void melee_disjoint(MeleeStat& m, float dt) noexcept { m.dy += 2.0f * dt; }
inline void wander_disjoint(WanderVel& w, float dt) noexcept { w.dx += 1.0f * dt; }

using ParPercGroup = miyako::group<miyako::AiState, miyako::TriggerMask, Health, Perception>;
using ParFleeGroup = miyako::group<FleeTag, FleeVel>;
using ParMeleeGroup = miyako::group<MeleeTag, MeleeStat>;
using ParWanderGroup = miyako::group<WanderTag, WanderVel>;

using ParBindings = miyako::ActionBindings<
    miyako::BindAction<"Flee",        ParFleeGroup,   flee_disjoint,   FleeTag>,
    miyako::BindAction<"MeleeStrike", ParMeleeGroup,  melee_disjoint,  MeleeTag>,
    miyako::BindAction<"Wander",      ParWanderGroup, wander_disjoint, WanderTag>
>;

using ParWorld = reisa::world<reisa::schema<reisa::capacity<N>, miyako::AiState, miyako::TriggerMask, Health,
                                            Perception, FleeTag, FleeVel, MeleeTag, MeleeStat, WanderTag, WanderVel,
                                            miyako::AiTransitionEvent, miyako::tick_dt>>;

namespace compiled_par {
    miyako::compile_bt<BenchBrain, ParWorld, ParPercGroup, ParBindings, miyako::AiTransitionEvent>!();
}

struct Inputs {
    float health, distance, health_pct, dist_norm, ammo_pct, threat;
};

inline Inputs inputs(std::size_t i) noexcept {
    Inputs in{};
    sample_agent_inputs(i, kSeed, in.health, in.distance, in.health_pct, in.dist_norm, in.ammo_pct,
                                       in.threat);
    return in;
}

inline void apply_branchless_actions(auto& w, float dt) noexcept {
    const float dx_flee = -4.0f * dt;
    const float dy_melee = 2.0f * dt;
    const float dx_wander = 1.0f * dt;
    w.template query<reisa::read<miyako::AiState>, reisa::write<Transform>>().each_chunk(
        [&](auto st, auto tr, std::size_t n) {
            const std::uint32_t* __restrict ps = st.current_state.p;
            float* __restrict x = tr.x.p;
            float* __restrict y = tr.y.p;
            for (std::size_t i = 0; i < n; ++i) {
                const std::uint32_t s = ps[i];
                x[i] += (s == 0u) ? dx_flee : ((s == 2u) ? dx_wander : 0.0f);
                y[i] += (s == 1u) ? dy_melee : 0.0f;
            }
        });
}

inline BenchWorld make_bt_world(bool warmup_steady = true) {
    auto w = std::move(*BenchWorld::open({}));
    for (std::size_t i = 0; i < N; ++i) {
        const auto in = inputs(i);
        (void)w.spawn(miyako::AiState{2u, 2u, 0u, 0u}, miyako::TriggerMask{}, Health{in.health, 100.0f},
                      Perception{in.distance, 0.0f}, Transform{0.0f, 0.0f});
    }
    if (warmup_steady) {
        compiled_bt::decide_avx512(w);
        if (!compiled_bt::commit_transitions(w)) std::terminate();
    }
    return w;
}

inline ParWorld make_par_world() {
    auto w = std::move(*ParWorld::open({}));
    w.resource<miyako::tick_dt>().seconds = kDt;
    for (std::size_t i = 0; i < N; ++i) {
        const auto in = inputs(i);
        (void)w.spawn(miyako::AiState{2u, 2u, 0u, 0u}, miyako::TriggerMask{}, Health{in.health, 100.0f},
                      Perception{in.distance, 0.0f}, FleeVel{}, MeleeStat{}, WanderVel{}, WanderTag{});
    }
    compiled_par::eval_conditions(w);
    compiled_par::eval_transitions(w);
    if (!compiled_par::commit_transitions(w)) std::terminate();
    return w;
}

inline double checksum_next_state(BenchWorld& w) {
    double checksum = 0.0;
    w.query<reisa::read<miyako::AiState>>().each(
        [&](reisa::entity, const miyako::AiState& s) { checksum += static_cast<double>(s.next_state); });
    return checksum;
}

inline double checksum_bt_step(BenchWorld& w) {
    double checksum = 0.0;
    w.query<reisa::read<miyako::AiState>, reisa::read<Transform>>().each(
        [&](reisa::entity, const miyako::AiState& s, const Transform& t) {
            checksum += static_cast<double>(t.x) + static_cast<double>(t.y) + static_cast<double>(s.current_state);
        });
    return checksum;
}

inline double checksum_parallel_actions(ParWorld& w) {
    double checksum = 0.0;
    w.query<reisa::read<WanderVel>>().each(
        [&](reisa::entity, const WanderVel& v) { checksum += static_cast<double>(v.dx); });
    return checksum;
}


// Utility AI profile: 4 desires, 8 response curves.
enum class Desire : std::uint32_t { attack = 0u, flee = 1u, heal = 2u, patrol = 3u };

struct [[=reisa::soa{}]] SensoryStats {
    float health_pct;
    float dist_norm;
    float ammo_pct;
    float threat;
};

using UtilGroup = miyako::group<miyako::AiState, miyako::AiUtilityScore, SensoryStats>;
using UtilWorld = reisa::world<reisa::schema<reisa::capacity<N>, miyako::AiState, miyako::AiUtilityScore, SensoryStats,
                                             miyako::AiTransitionEvent>>;

constexpr auto c_atk_hp = miyako::ResponseCurve::Logistic(0.0f, 1.0f, 8.0f, 0.35f, false);
constexpr auto c_atk_dist = miyako::ResponseCurve::Linear(0.0f, 1.0f, 1.0f, 0.0f, true);
constexpr auto c_flee_hp = miyako::ResponseCurve::Smoothstep(0.0f, 1.0f, true);
constexpr auto c_flee_th = miyako::ResponseCurve::Polynomial(0.0f, 1.0f, 0.05f, 0.45f, 0.50f);
constexpr auto c_heal_hp = miyako::ResponseCurve::Gaussian(0.0f, 1.0f, 0.2f, 0.25f);
constexpr auto c_patrol_st = miyako::ResponseCurve::Step(0.0f, 1.0f, 0.5f, 0.35f, 0.05f);

using CombatUtility = miyako::UtilityProfile<
    miyako::UtilityAction<Desire::attack, miyako::CombineMode::compensated_product,
        miyako::Consideration<&SensoryStats::health_pct, c_atk_hp, 1.0f>,
        miyako::Consideration<&SensoryStats::dist_norm, c_atk_dist, 1.0f>,
        miyako::Consideration<&SensoryStats::ammo_pct, miyako::ResponseCurve::Linear(0.0f, 1.0f), 1.0f>
    >,
    miyako::UtilityAction<Desire::flee, miyako::CombineMode::product,
        miyako::Consideration<&SensoryStats::health_pct, c_flee_hp, 1.0f>,
        miyako::Consideration<&SensoryStats::threat, c_flee_th, 1.0f>
    >,
    miyako::UtilityAction<Desire::heal, miyako::CombineMode::weighted_sum,
        miyako::Consideration<&SensoryStats::health_pct, c_heal_hp, 2.0f>,
        miyako::Consideration<&SensoryStats::dist_norm, miyako::ResponseCurve::Linear(0.0f, 1.0f), 1.0f>
    >,
    miyako::UtilityAction<Desire::patrol, miyako::CombineMode::minimum,
        miyako::Consideration<&SensoryStats::threat, c_patrol_st, 1.0f>
    >
>;

inline UtilWorld make_util_world(bool warmup = true, std::size_t count = N) {
    auto w = std::move(*UtilWorld::open({}));
    for (std::size_t i = 0; i < count; ++i) {
        const auto in = inputs(i);
        (void)w.spawn(miyako::AiState{}, miyako::AiUtilityScore{},
                      SensoryStats{in.health_pct, in.dist_norm, in.ammo_pct, in.threat});
    }
    if (warmup) miyako::evaluate_utility<UtilGroup, CombatUtility, void>(w);
    return w;
}

inline double checksum_utility(UtilWorld& w) {
    double checksum = 0.0;
    w.query<reisa::read<miyako::AiUtilityScore>>().each([&](reisa::entity, const miyako::AiUtilityScore& u) {
        checksum += static_cast<double>(u.last_best_score) + static_cast<double>(u.last_winner);
    });
    return checksum;
}


// A fixed ring of decision traces, bound through miyako::trace_ref.
struct ring_sink {
    std::array<miyako::trace_event, 4096> entries{};
    std::uint64_t total = 0;
    void on_trace(const miyako::trace_event& e) noexcept { entries[total++ & 4095u] = e; }
};

inline constexpr std::size_t spatial_count = 16384u;
using SpatialGrid = ibuki::SpatialHashGrid<reisa::entity, 65536, 16384>;

struct SpatialPoints {
    std::vector<float> xs, ys;
};

inline SpatialPoints spatial_points() {
    SpatialPoints p{std::vector<float>(spatial_count), std::vector<float>(spatial_count)};
    for (std::size_t i = 0; i < spatial_count; ++i) {
        const auto in = inputs(i);
        p.xs[i] = in.health_pct * 128.0f;
        p.ys[i] = in.dist_norm * 128.0f;
    }
    return p;
}

}
