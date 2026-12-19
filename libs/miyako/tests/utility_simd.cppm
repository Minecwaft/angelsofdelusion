export module miyako_tests.utility_simd;
import std;
import reisa;
import miyako.ecs;
import madi.bench;
import madi;

export namespace miyako::tests {
[[=madi::Suite{"utility", "avx512 score_utility! matches the scalar oracle across tail entity counts"}]]
void utility_avx512_vs_scalar_parity();
}

module :private;
namespace miyako::tests {
// The test oracle: the curve formulas the AVX-512 kernel implements, with the same operations in
// the same order (explicit std::fma), so the comparison is bit-exact.
constexpr float reference_curve(const ResponseCurve& c, float x) noexcept {
    float u = (x - c.min_in) * c.inv_span;
    if (!(u > 0.0f)) u = 0.0f;
    if (u > 1.0f) u = 1.0f;
    if (c.invert) u = 1.0f - u;
    float y = match (c.kind) -> float {
        case CurveKind::linear => std::fma(c.p1, u, c.p0);
        case CurveKind::polynomial => std::fma(std::fma(std::fma(std::fma(c.p4, u, c.p3), u, c.p2), u, c.p1), u, c.p0);
        case CurveKind::smoothstep => (u * u) * std::fma(u, -2.0f, 3.0f);
        case CurveKind::logistic => std::fma((c.p0 * (u - c.p1)) / (1.0f + std::abs(c.p0 * (u - c.p1))), 0.5f, 0.5f);
        case CurveKind::gaussian => 1.0f / std::fma((u - c.p0) * c.p1, (u - c.p0) * c.p1, 1.0f);
        case CurveKind::step => (u >= c.p0) ? c.p2 : c.p1;
    };
    if (!(y > 0.0f)) y = 0.0f;
    if (y > 1.0f) y = 1.0f;
    return y;
}

template <class Action> struct reference_action;
template <auto Target, CombineMode Mode, class... Cs> struct reference_action<UtilityAction<Target, Mode, Cs...>> {
    static constexpr std::uint32_t state = static_cast<std::uint32_t>(Target);
    template <class Row> static float score(const Row& row) noexcept {
        if constexpr (sizeof...(Cs) == 0u) {
            return 0.0f;
        } else if constexpr (Mode == CombineMode::weighted_sum) {
            constexpr float weight_sum = (0.0f + ... + Cs::weight);
            constexpr float inv_w = weight_sum > 0.0f ? (1.0f / weight_sum) : 1.0f;
            float acc = 0.0f;
            ((acc = std::fma(reference_curve(Cs::curve, row.*Cs::field_ptr), Cs::weight * inv_w, acc)), ...);
            return acc;
        } else if constexpr (Mode == CombineMode::minimum) {
            float acc = 1.0f;
            ((acc = std::min(acc, reference_curve(Cs::curve, row.*Cs::field_ptr))), ...);
            return acc;
        } else {
            float acc = 1.0f;
            ((acc *= reference_curve(Cs::curve, row.*Cs::field_ptr)), ...);
            if constexpr (Mode == CombineMode::compensated_product && sizeof...(Cs) > 1u) {
                constexpr float mod_factor = 1.0f - (1.0f / static_cast<float>(sizeof...(Cs)));
                acc = std::fma((1.0f - acc) * mod_factor, acc, acc);
            }
            return acc;
        }
    }
};
struct reference_choice { std::uint32_t winner; float score; };
template <class Profile> struct reference_profile;
template <class... Actions> struct reference_profile<UtilityProfile<Actions...>> {
    template <class Row> static reference_choice choose(const Row& row, std::uint32_t current, float hysteresis) noexcept {
        reference_choice best{0u, -1.0f};
        template for (constexpr auto a : {^^Actions...}) {
            using A = reference_action<typename[:a:]>;
            float s = A::score(row);
            if (hysteresis > 0.0f && current == A::state) s += hysteresis;
            if (s > best.score) best = {A::state, s};
        }
        return best;
    }
};
}

namespace miyako::tests::util {

enum class Desire : std::uint32_t {
    attack = 0u,
    flee = 1u,
    heal = 2u,
    patrol = 3u,
};

struct [[=reisa::soa{}]] SensoryStats {
    float health_pct{1.0f};
    float dist_norm{0.5f};
    float ammo_pct{1.0f};
    float threat{0.2f};
};

using UtilGroup = miyako::group<miyako::AiState, miyako::AiUtilityScore, SensoryStats>;
using UtilWorld = reisa::world<reisa::schema<reisa::capacity<512>, miyako::AiState, miyako::AiUtilityScore,
                                             SensoryStats, miyako::AiTransitionEvent4K>>;

constexpr auto c_attack_hp = miyako::ResponseCurve::Logistic(0.0f, 1.0f, 8.0f, 0.35f, false);
constexpr auto c_attack_dist = miyako::ResponseCurve::Linear(0.0f, 1.0f, 1.0f, 0.0f, true);
constexpr auto c_flee_hp = miyako::ResponseCurve::Smoothstep(0.0f, 1.0f, true);
constexpr auto c_flee_threat = miyako::ResponseCurve::Polynomial(0.0f, 1.0f, 0.05f, 0.45f, 0.50f);
constexpr auto c_heal_hp = miyako::ResponseCurve::Gaussian(0.0f, 1.0f, 0.2f, 0.25f);
constexpr auto c_patrol_step = miyako::ResponseCurve::Step(0.0f, 1.0f, 0.5f, 0.35f, 0.05f);

static_assert(reference_curve(c_attack_dist, 0.25f) == 0.75f);
static_assert(reference_curve(c_patrol_step, 0.8f) == 0.05f);
static_assert(reference_curve(c_patrol_step, 0.2f) == 0.35f);

using CombatUtility = miyako::UtilityProfile<
    miyako::UtilityAction<Desire::attack, miyako::CombineMode::compensated_product,
        miyako::Consideration<&SensoryStats::health_pct, c_attack_hp, 1.0f>,
        miyako::Consideration<&SensoryStats::dist_norm, c_attack_dist, 1.0f>,
        miyako::Consideration<&SensoryStats::ammo_pct, miyako::ResponseCurve::Linear(0.0f, 1.0f), 1.0f>
    >,
    miyako::UtilityAction<Desire::flee, miyako::CombineMode::product,
        miyako::Consideration<&SensoryStats::health_pct, c_flee_hp, 1.0f>,
        miyako::Consideration<&SensoryStats::threat, c_flee_threat, 1.0f>
    >,
    miyako::UtilityAction<Desire::heal, miyako::CombineMode::weighted_sum,
        miyako::Consideration<&SensoryStats::health_pct, c_heal_hp, 2.0f>,
        miyako::Consideration<&SensoryStats::dist_norm, miyako::ResponseCurve::Linear(0.0f, 1.0f), 1.0f>
    >,
    miyako::UtilityAction<Desire::patrol, miyako::CombineMode::minimum,
        miyako::Consideration<&SensoryStats::threat, c_patrol_step, 1.0f>
    >
>;

}

namespace miyako::tests {

// Every row, in a full block or the masked tail, must equal the oracle bit for bit (peers may
// order rows differently). 4113 inputs spread over and past [0, 1], ending in a 1-row tail.
template<ResponseCurve Curve> void check_curve_bits() {
    using Profile = UtilityProfile<UtilityAction<util::Desire::attack, CombineMode::product,
        Consideration<&util::SensoryStats::health_pct, Curve, 1.0f>>>;
    constexpr unsigned n = 4113;
    auto world = std::move(*util::UtilWorld::open({.capacity = n}));
    std::vector<reisa::entity> entities(n);
    std::vector<float> inputs(n);
    std::uint32_t seed = 0x9e3779b9u;
    for (unsigned i = 0; i < n; ++i) {
        seed = seed * 1664525u + 1013904223u;
        inputs[i] = float(seed >> 8) * (1.4f / 16777216.0f) - 0.2f;
        entities[i] = *world.spawn(AiState{}, AiUtilityScore{}, util::SensoryStats{inputs[i]});
    }
    miyako::score_utility<util::UtilGroup, Profile, AiTransitionEvent4K, 0.0f>!(world);
    unsigned mismatches = 0;
    for (unsigned i = 0; i < n; ++i) {
        const auto score = world.get<AiUtilityScore>(entities[i])->last_best_score;
        const auto expected = reference_curve(Curve, inputs[i]);
        mismatches += std::bit_cast<unsigned>(score) != std::bit_cast<unsigned>(expected);
    }
    madi::EXPECT!(mismatches == 0u);
}

void utility_avx512_vs_scalar_parity() {
    check_curve_bits<ResponseCurve::Gaussian(0, 1)>();
    check_curve_bits<util::c_attack_hp>();
    check_curve_bits<ResponseCurve::Logistic(0.0f, 1.0f, 8.0f, 0.35f, true)>();
    check_curve_bits<util::c_flee_hp>();
    check_curve_bits<ResponseCurve::Smoothstep(0.1f, 0.9f, false)>();
    check_curve_bits<util::c_flee_threat>();
    check_curve_bits<util::c_heal_hp>();
    check_curve_bits<util::c_attack_dist>();
    check_curve_bits<util::c_patrol_step>();
    for (std::uint32_t count : {0u, 1u, 15u, 16u, 17u, 31u, 32u, 33u, 257u, 8193u}) {
        auto w_zmm = std::move(*util::UtilWorld::open({.capacity = std::max(1u, count)}));
        std::vector<reisa::entity> ez;
        std::vector<reference_choice> expected;
        unsigned changes = 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            constexpr float edges[]{std::numeric_limits<float>::quiet_NaN(),
                std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), -0.0f};
            const float hp = i < 4 ? edges[i] : static_cast<float>(i % 101u) * 0.01f;
            const float dist = static_cast<float>((i * 7u) % 101u) * 0.01f;
            const float ammo = (i % 5u == 0u) ? 0.1f : 0.9f;
            const float threat = static_cast<float>((i * 13u) % 101u) * 0.01f;
            const miyako::AiState init{static_cast<std::uint32_t>(util::Desire::patrol), 0u, 0u, 0u};
            const util::SensoryStats sens{hp, dist, ammo, threat};
            ez.push_back(*w_zmm.spawn(init, miyako::AiUtilityScore{}, sens));
            expected.push_back(reference_profile<util::CombatUtility>::choose(sens, init.current_state, 0.05f));
            changes += expected.back().winner != init.current_state;
        }

        const auto measured = madi::bench::count([&] {
            miyako::score_utility<util::UtilGroup, util::CombatUtility, miyako::AiTransitionEvent4K, 0.05f>!(w_zmm);
        });
        madi::REQUIRE!(measured.has_value());
        madi::EXPECT!(measured->allocations == 0u);
        auto &events = w_zmm.events<AiTransitionEvent4K>();
        unsigned seen = 0;
        auto drained = events.drain_targets([&](reisa::entity e) -> reisa::result<void> {
            ++seen;
            return w_zmm.patch<AiState>(e, [](AiState &s) { s.current_state = s.next_state; });
        });
        madi::EXPECT!(drained && events.dropped() == 0 && seen == changes);
        if (count > 4096) madi::EXPECT!(seen > 4096);
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto uz = w_zmm.get<miyako::AiUtilityScore>(ez[i]);
            madi::EXPECT!(uz->last_winner == expected[i].winner);
            madi::EXPECT!(w_zmm.get<AiState>(ez[i])->current_state == uz->last_winner);
            madi::EXPECT!(std::bit_cast<std::uint32_t>(uz->last_best_score) == std::bit_cast<std::uint32_t>(expected[i].score));
        }
    }
}

}
