module;
#include <immintrin.h>

export module miyako.ecs:utility;
import hoshino;
export import std;
export import reisa;
export import :core;
import :codegen;

export namespace miyako {

enum class CurveKind : std::uint8_t {
    linear = 0,
    polynomial = 1,
    smoothstep = 2,
    logistic = 3,
    gaussian = 4,
    step = 5,
};

enum class CombineMode : std::uint8_t {
    product = 0,
    compensated_product = 1,
    weighted_sum = 2,
    minimum = 3,
};

/// Structural response curve descriptor usable directly as a C++29 NTTP.
struct [[gnu::explicit_padding, gnu::size_le(32), gnu::align_eq(4)]] ResponseCurve {
    CurveKind kind{CurveKind::linear};
    bool invert{false};
    float min_in{0.0f};
    float inv_span{1.0f};
    float p0{0.0f};
    float p1{1.0f};
    float p2{0.0f};
    float p3{0.0f};
    float p4{0.0f};

    static consteval float safe_inv_span(float min_v, float max_v) {
        const float span = max_v - min_v;
        return span != 0.0f ? (1.0f / span) : 1.0f;
    }

    static consteval ResponseCurve Linear(float min_v, float max_v,
                                          float slope = 1.0f, float intercept = 0.0f,
                                          bool invert = false) noexcept {
        return {CurveKind::linear, invert, {}, min_v, safe_inv_span(min_v, max_v),
                intercept, slope, 0.0f, 0.0f, 0.0f};
    }

    static consteval ResponseCurve Polynomial(float min_v, float max_v,
                                              float c0, float c1, float c2 = 0.0f,
                                              float c3 = 0.0f, float c4 = 0.0f,
                                              bool invert = false) noexcept {
        return {CurveKind::polynomial, invert, {}, min_v, safe_inv_span(min_v, max_v),
                c0, c1, c2, c3, c4};
    }

    static consteval ResponseCurve Smoothstep(float min_v, float max_v,
                                              bool invert = false) noexcept {
        return {CurveKind::smoothstep, invert, {}, min_v, safe_inv_span(min_v, max_v),
                0.0f, 0.0f, 3.0f, -2.0f, 0.0f};
    }

    static consteval ResponseCurve Logistic(float min_v, float max_v,
                                            float steepness = 8.0f, float midpoint = 0.5f,
                                            bool invert = false) noexcept {
        return {CurveKind::logistic, invert, {}, min_v, safe_inv_span(min_v, max_v),
                steepness, midpoint, 0.0f, 0.0f, 0.0f};
    }

    static consteval ResponseCurve Gaussian(float min_v, float max_v,
                                            float center = 0.5f, float width = 0.25f,
                                            bool invert = false) noexcept {
        const float inv_w = width != 0.0f ? (1.0f / width) : 4.0f;
        return {CurveKind::gaussian, invert, {}, min_v, safe_inv_span(min_v, max_v),
                center, inv_w, 0.0f, 0.0f, 0.0f};
    }

    static consteval ResponseCurve Step(float min_v, float max_v,
                                        float threshold = 0.5f, float low_val = 0.0f,
                                        float high_val = 1.0f, bool invert = false) noexcept {
        return {CurveKind::step, invert, {}, min_v, safe_inv_span(min_v, max_v),
                threshold, low_val, high_val, 0.0f, 0.0f};
    }
};

/// Single sensory consideration binding a component float field pointer, curve, and weight.
template <auto FieldPtr, ResponseCurve Curve, float Weight = 1.0f>
struct Consideration {
    static constexpr auto field_ptr = FieldPtr;
    static constexpr ResponseCurve curve = Curve;
    static constexpr float weight = Weight;
};

/// Single Utility AI desire/action binding target state ID, combine mode, and considerations.
template <auto TargetState, CombineMode Mode, typename... Considerations>
struct UtilityAction {
    static constexpr auto target_state = TargetState;
    static constexpr CombineMode mode = Mode;
    static constexpr std::size_t consideration_count = sizeof...(Considerations);
};

/// Full Utility AI scoring profile evaluated over the group's soa columns.
template <typename... Actions>
struct UtilityProfile {
    static constexpr std::size_t action_count = sizeof...(Actions);
};

namespace utility::detail {

template <ResponseCurve C>
[[=hoshino::hot]] [[gnu::always_inline]] inline __m512 eval_curve_avx512(__m512 x) noexcept {
    const __m512 v_zero = _mm512_setzero_ps();
    const __m512 v_one = _mm512_set1_ps(1.0f);
    const __m512 v_neg_min = _mm512_set1_ps(-C.min_in);
    const __m512 v_inv_span = _mm512_set1_ps(C.inv_span);

    // u = clamp((x - min_in) * inv_span, 0, 1) via FMA
    __m512 u = _mm512_fmadd_ps(_mm512_add_ps(x, v_neg_min), v_inv_span, v_zero);
    u = _mm512_min_ps(_mm512_max_ps(u, v_zero), v_one);
    if constexpr (C.invert) {
        u = _mm512_sub_ps(v_one, u);
    }

    __m512 y;
    if constexpr (C.kind == CurveKind::linear) {
        y = _mm512_fmadd_ps(u, _mm512_set1_ps(C.p1), _mm512_set1_ps(C.p0));
    } else if constexpr (C.kind == CurveKind::polynomial) {
        __m512 acc = _mm512_set1_ps(C.p4);
        acc = _mm512_fmadd_ps(acc, u, _mm512_set1_ps(C.p3));
        acc = _mm512_fmadd_ps(acc, u, _mm512_set1_ps(C.p2));
        acc = _mm512_fmadd_ps(acc, u, _mm512_set1_ps(C.p1));
        y = _mm512_fmadd_ps(acc, u, _mm512_set1_ps(C.p0));
    } else if constexpr (C.kind == CurveKind::smoothstep) {
        const __m512 u2 = _mm512_mul_ps(u, u);
        const __m512 term = _mm512_fmadd_ps(u, _mm512_set1_ps(-2.0f), _mm512_set1_ps(3.0f));
        y = _mm512_mul_ps(u2, term);
    } else if constexpr (C.kind == CurveKind::logistic) {
        const __m512 z = _mm512_mul_ps(_mm512_set1_ps(C.p0), _mm512_sub_ps(u, _mm512_set1_ps(C.p1)));
        const __m512 sign_mask = _mm512_castsi512_ps(_mm512_set1_epi32(static_cast<int>(0x80000000u)));
        const __m512 az = _mm512_andnot_ps(sign_mask, z);
        const __m512 denom = _mm512_add_ps(v_one, az);
        const __m512 half = _mm512_set1_ps(0.5f);
        y = _mm512_fmadd_ps(_mm512_div_ps(z, denom), half, half);
    } else if constexpr (C.kind == CurveKind::gaussian) {
        const __m512 z = _mm512_mul_ps(_mm512_sub_ps(u, _mm512_set1_ps(C.p0)), _mm512_set1_ps(C.p1));
        const __m512 denom = _mm512_fmadd_ps(z, z, v_one);
        y = _mm512_div_ps(v_one, denom);
    } else {
        const __mmask16 mask = _mm512_cmp_ps_mask(u, _mm512_set1_ps(C.p0), _CMP_GE_OQ);
        y = _mm512_mask_blend_ps(mask, _mm512_set1_ps(C.p1), _mm512_set1_ps(C.p2));
    }

    return _mm512_min_ps(_mm512_max_ps(y, v_zero), v_one);
}

template <typename ActionT>
struct ActionEvaluator;

template <auto TargetState, CombineMode Mode, typename... Cs>
struct ActionEvaluator<UtilityAction<TargetState, Mode, Cs...>> {
    static constexpr std::uint32_t state_id = static_cast<std::uint32_t>(TargetState);
    using owners = std::tuple<typename ::miyako::detail::member_ptr_traits<decltype(Cs::field_ptr)>::owner...>;

    // Scores 16 rows from `base`. A tail block loads only the lanes in `k` (the rest read as zero
    // and are never stored), so every row runs the same instructions wherever it lands.
    template <bool Tail, typename TuplePtrs>
    [[gnu::always_inline]] inline static __m512 eval_16(const TuplePtrs& ptrs, std::size_t base, __mmask16 k) noexcept {
        if constexpr (sizeof...(Cs) == 0u) {
            return _mm512_setzero_ps();
        } else {
            const auto &[...column] = ptrs;
            const auto load = [&](const float* p) noexcept {
                if constexpr (Tail) return _mm512_maskz_loadu_ps(k, p + base);
                else return _mm512_loadu_ps(p + base);
            };
            match constexpr (Mode) {
                case CombineMode::product or CombineMode::compensated_product => {
                    __m512 acc = _mm512_set1_ps(1.0f);
                    ((acc = _mm512_mul_ps(
                        acc,
                        eval_curve_avx512<Cs::curve>(load(column)))), ...);
                    if constexpr (Mode == CombineMode::compensated_product && sizeof...(Cs) > 1u) {
                        // Dave Mark's geometric compensation scaled monotonically without pow().
                        constexpr float mod_factor = 1.0f - (1.0f / static_cast<float>(sizeof...(Cs)));
                        const __m512 make_up = _mm512_mul_ps(_mm512_sub_ps(_mm512_set1_ps(1.0f), acc),
                                                             _mm512_set1_ps(mod_factor));
                        acc = _mm512_fmadd_ps(make_up, acc, acc);
                    }
                    return acc;
                }
                case CombineMode::weighted_sum => {
                    __m512 acc = _mm512_setzero_ps();
                    constexpr float weight_sum = (0.0f + ... + Cs::weight);
                    constexpr float inv_w = weight_sum > 0.0f ? (1.0f / weight_sum) : 1.0f;
                    ((acc = _mm512_fmadd_ps(
                        eval_curve_avx512<Cs::curve>(load(column)),
                        _mm512_set1_ps(Cs::weight * inv_w),
                        acc)), ...);
                    return acc;
                }
                case CombineMode::minimum => {
                    __m512 acc = _mm512_set1_ps(1.0f);
                    ((acc = _mm512_min_ps(
                        acc,
                        eval_curve_avx512<Cs::curve>(load(column)))), ...);
                    return acc;
                }
            }
        }
    }

    template <typename ViewOf>
    static auto gather_ptrs(const ViewOf& view_of) noexcept {
        return std::make_tuple(gather_one<Cs>(view_of)...);
    }

    template <typename C, typename ViewOf>
    static const float* gather_one(const ViewOf& view_of) noexcept {
        using owner = typename ::miyako::detail::member_ptr_traits<decltype(C::field_ptr)>::owner;
        const auto view = view_of(std::type_identity<owner>{});
        return view.[: ::miyako::detail::column_of<decltype(view), C::field_ptr>() :].p;
    }
};

template <typename World, typename Group, typename QueueComp, typename ProfileT>
struct UtilityRunner;

template <typename World, typename... Members, typename Model, typename... Actions>
struct UtilityRunner<World, ::miyako::group<Members...>, Model, UtilityProfile<Actions...>> {
    using QueueComp=typename model_traits<Model>::events;
    using AiState=typename model_traits<Model>::state;
    using AiUtilityScore=typename model_traits<Model>::score;
    static_assert(sizeof...(Actions) > 0u, "UtilityProfile requires at least one UtilityAction");
    static constexpr bool has_score = (std::is_same_v<Members, AiUtilityScore> || ...);
    static constexpr bool emit_queue = !std::same_as<QueueComp, void>;

    static consteval std::vector<std::meta::info> owner_types() {
        std::vector<std::meta::info> out;
        template for (constexpr auto a : {^^Actions...}) {
            using owners = typename ActionEvaluator<typename[:a:]>::owners;
            template for (constexpr auto i : std::views::iota(0uz, std::tuple_size_v<owners>)) {
                constexpr auto owner = std::meta::dealias(^^std::tuple_element_t<i, owners>);
                if (!::miyako::detail::contains_type(out, owner)) out.push_back(owner);
            }
        }
        return out;
    }

    // The pass writes AiState (and AiUtilityScore when the group has it) and reads every component
    // a consideration reads.
    static consteval std::vector<std::meta::info> writes() {
        std::vector<std::meta::info> w{std::meta::dealias(^^AiState)};
        if (has_score) w.push_back(std::meta::dealias(^^AiUtilityScore));
        return w;
    }
    static constexpr auto query = ::miyako::detail::column_query(^^::miyako::group<Members...>, owner_types(), writes());
    static consteval bool all_soa() {
        template for (constexpr auto t : query.columns)
            if (!::miyako::detail::is_soa<World, typename[:t:]>()) return false;
        return true;
    }

    // Scores one run of n rows: 16-wide blocks, then one masked block for the last n % 16 rows.
    template <typename Views, typename Events>
    [[=hoshino::hot]] [[gnu::always_inline]] inline static void run_rows(const Views& views, const ::reisa::entity* __restrict p_ents,
                                                std::size_t n, Events* events, float hysteresis_bonus) noexcept {
        const auto view_of = [&]<class T>(std::type_identity<T>) { return std::get<query.index(^^T)>(views); };
        const auto st = view_of(std::type_identity<AiState>{});
        const std::uint32_t* __restrict p_cur = st.current_state.p;
        std::uint32_t* __restrict p_next = st.next_state.p;
        float* __restrict p_best_score = nullptr;
        std::uint32_t* __restrict p_best_winner = nullptr;
        if constexpr (has_score) {
            const auto sc = view_of(std::type_identity<AiUtilityScore>{});
            p_best_score = sc.last_best_score.p;
            p_best_winner = sc.last_winner.p;
        }
        const auto action_ptrs = std::make_tuple(ActionEvaluator<Actions>::gather_ptrs(view_of)...);
        const bool use_hyst = (hysteresis_bonus > 0.0f);
        const __m512 v_hyst = _mm512_set1_ps(hysteresis_bonus);

        const auto block = [&]<bool Tail>(std::size_t i, __mmask16 k) noexcept {
            const __m512i v_cur = Tail ? _mm512_maskz_loadu_epi32(k, p_cur + i) : _mm512_loadu_si512(p_cur + i);
            __m512 best_score = _mm512_set1_ps(-1.0f);
            __m512i best_id = _mm512_setzero_si512();

            template for (constexpr auto Is : std::views::iota(0uz, std::size_t(sizeof...(Actions)))) {
                using Eval = ActionEvaluator<Actions...[Is]>;
                __m512 s = Eval::template eval_16<Tail>(std::get<Is>(action_ptrs), i, k);
                const __m512i aid = _mm512_set1_epi32(static_cast<int>(Eval::state_id));
                if (use_hyst) {
                    const __mmask16 km_cur = _mm512_cmpeq_epi32_mask(v_cur, aid);
                    s = _mm512_mask_add_ps(s, km_cur, s, v_hyst);
                }
                const __mmask16 gt = _mm512_cmp_ps_mask(s, best_score, _CMP_GT_OQ);
                best_score = _mm512_mask_blend_ps(gt, best_score, s);
                best_id = _mm512_mask_blend_epi32(gt, best_id, aid);
            }

            if constexpr (Tail) {
                _mm512_mask_storeu_epi32(p_next + i, k, best_id);
                if constexpr (has_score) {
                    _mm512_mask_storeu_ps(p_best_score + i, k, best_score);
                    _mm512_mask_storeu_epi32(p_best_winner + i, k, best_id);
                }
            } else {
                _mm512_storeu_si512(p_next + i, best_id);
                if constexpr (has_score) {
                    _mm512_storeu_ps(p_best_score + i, best_score);
                    _mm512_storeu_si512(p_best_winner + i, best_id);
                }
            }
            if constexpr (emit_queue) {
                std::uint32_t cm = _mm512_mask_cmpneq_epi32_mask(k, best_id, v_cur);
                while (cm != 0u) [[unlikely]] {
                    const unsigned lane = static_cast<unsigned>(std::countr_zero(cm));
                    cm &= (cm - 1u);
                    events->mark_target(p_ents[i + lane]);
                }
            }
        };

        std::size_t i = 0u;
        for (; i + 16u <= n; i += 16u) block.template operator()<false>(i, __mmask16(0xFFFFu));
        if (i < n) block.template operator()<true>(i, static_cast<__mmask16>((1u << (n - i)) - 1u));
    }

    static void run(World& w, float hysteresis_bonus) noexcept {
        static_assert(all_soa(), "miyako::evaluate_utility loads whole columns; store AiState, AiUtilityScore and "
                                 "every component a consideration reads soa ([[=reisa::soa{}]])");
        using terms_t = [:query.type:];
        auto* events = [&] {
            if constexpr (emit_queue) return &w.template events<QueueComp>();
            else return static_cast<int*>(nullptr);
        }();
        terms_t::query(w).each_chunk([&](const ::reisa::entity* ents, auto... args) {
            const auto [...columns, n] = std::make_tuple(args...);
            const auto view_tuple = std::make_tuple(columns...);
            run_rows(view_tuple, ents, n, events, hysteresis_bonus);
        });
    }
};

}

/// Scores a UtilityProfile over the group's soa columns, 16 entities at a time with AVX-512 (the
/// last block masked), writing AiState::next_state (plus AiUtilityScore when the group has it) and
/// queueing a transition event for each entity whose winner changed (QueueComp = void: none).
template <typename Group, typename ProfileT, typename QueueComp = AiTransitionEvent, typename World>
inline void evaluate_utility(World& w, float hysteresis_bonus = 0.0f) noexcept {
    utility::detail::UtilityRunner<World, Group, QueueComp, ProfileT>::run(w, hysteresis_bonus);
}

/// Language macro scoring a UtilityProfile over `w`:
///   miyako::score_utility<AiGroup, CombatUtility>!(w);
///   miyako::score_utility<AiGroup, CombatUtility, AiTransitionEvent, 0.05f>!(w);
template <typename Group, typename ProfileT, typename QueueComp = AiTransitionEvent, float HysteresisBonus = 0.0f>
__macro score_utility(auto& reg) {
    constexpr auto gt = ^^Group;
    constexpr auto pt = ^^ProfileT;
    constexpr auto qt = ^^QueueComp;
    constexpr auto hb = std::meta::reflect_constant(HysteresisBonus);
    return ^^{
        ::miyako::evaluate_utility<$gt, $pt, $qt>(($reg), ($hb))
    };
}

}
