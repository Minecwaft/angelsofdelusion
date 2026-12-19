module;
#include <immintrin.h>

export module miyako.ecs:bt;
import hoshino;
export import std;
export import reisa;
export import :core;
import :codegen;
export import :trace;

export namespace miyako {

/// Priority Selector composite: selects first child whose entry condition holds.
template <typename... Children>
struct Selector {};

/// Reactive Sequence composite: evaluates leading Condition<...> guards and runs leaf Action.
template <typename... Children>
struct Sequence {};

/// Stateful Sequence composite: tracks current child step inside synthesized AiMemory.
template <typename... Children>
struct MemorySequence {};

/// Stateful Repeat decorator: runs Child up to `Count` completions using AiMemory counter.
template <std::size_t Count, typename Child>
struct Repeat {
    static constexpr std::size_t count = Count;
};

/// Stateful Cooldown decorator: enforces `Ticks` cooldown in AiMemory after Child exits.
template <std::uint32_t Ticks, typename Child>
struct Cooldown {
    static constexpr std::uint32_t ticks = Ticks;
};

/// Inverter decorator: negates a Condition (or another Inverter); composites are rejected.
template <typename Child>
struct Inverter {};

/// Succeeder decorator: treats child failure as success.
template <typename Child>
struct Succeeder {};

enum class ParallelPolicy : std::uint8_t {
    require_all = 0,
    require_one = 1,
};

/// Reserved DSL declaration. Flattening rejects both policies until multi-action execution is defined.
template <ParallelPolicy Policy, typename... Children>
struct Parallel {
    static constexpr ParallelPolicy policy = Policy;
};

/// Comparison operators for explicit AVX-512 SIMD condition predicates.
enum class CmpOp : std::uint8_t {
    lt = 0,
    le = 1,
    gt = 2,
    ge = 3,
};

/// Explicit AVX-512 SIMD predicate descriptor evaluated directly via _mm512_load_ps + _mm512_cmp_ps_mask.
template <auto FieldPtr, CmpOp Op, float Threshold>
struct SimdCmp {
    using owner_type = typename hoshino::reflection::member_ptr_traits<decltype(FieldPtr)>::owner;
    static constexpr auto field_ptr = FieldPtr;
    static constexpr CmpOp op = Op;
    static constexpr float threshold = Threshold;
    static constexpr std::meta::info _miyako_owner = ^^owner_type;

    template <typename Comp>
    static constexpr bool test(const Comp& c) noexcept {
        const float v = c.*FieldPtr;
        if constexpr (Op == CmpOp::lt) return v < Threshold;
        else if constexpr (Op == CmpOp::le) return v <= Threshold;
        else if constexpr (Op == CmpOp::gt) return v > Threshold;
        else return v >= Threshold;
    }

    template <typename Comp>
    constexpr bool operator()(const Comp& c) const noexcept {
        return test(c);
    }
};

template <auto FieldPtr, float Threshold>
using lt_t = SimdCmp<FieldPtr, CmpOp::lt, Threshold>;

template <auto FieldPtr, float Threshold>
using le_t = SimdCmp<FieldPtr, CmpOp::le, Threshold>;

template <auto FieldPtr, float Threshold>
using gt_t = SimdCmp<FieldPtr, CmpOp::gt, Threshold>;

template <auto FieldPtr, float Threshold>
using ge_t = SimdCmp<FieldPtr, CmpOp::ge, Threshold>;

template <auto FieldPtr, float Threshold>
inline constexpr SimdCmp<FieldPtr, CmpOp::lt, Threshold> lt{};

template <auto FieldPtr, float Threshold>
inline constexpr SimdCmp<FieldPtr, CmpOp::le, Threshold> le{};

template <auto FieldPtr, float Threshold>
inline constexpr SimdCmp<FieldPtr, CmpOp::gt, Threshold> gt{};

template <auto FieldPtr, float Threshold>
inline constexpr SimdCmp<FieldPtr, CmpOp::ge, Threshold> ge{};

/// Named Condition leaf evaluated in Phase 1 and packed into TriggerMask.
template <FixedString Name, auto Pred>
struct Condition {
    static constexpr auto name = Name;
    static constexpr auto predicate = Pred;
    static constexpr const char* _miyako_name = std::define_static_string(Name.view());

    template <class... Args>
    static constexpr bool test(Args&&... args) noexcept {
        return static_cast<bool>(Pred(std::forward<Args>(args)...));
    }
};

/// Named Action leaf flattened into a flat FSM state.
/// Can specify logic inline (`Action<"Flee", FleeFn>`) or symbolically (`Action<"Flee">`)
/// bound via ActionBindings<BindAction<...>>.
template <FixedString Name, auto Fn = nullptr>
struct Action {
    static constexpr auto name = Name;
    static constexpr auto fn = Fn;
    static constexpr const char* _miyako_name = std::define_static_string(Name.view());
};

/// Binds a symbolic Action<"Name"> to the miyako::group its system runs over, its callable, and an
/// optional StateTag that commit_transitions inserts on entry and removes on exit.
template <FixedString Name, typename TargetGroup, auto Fn, typename StateTag = void>
struct BindAction {
    static constexpr auto name = Name;
    static constexpr auto fn = Fn;
    using group_type = TargetGroup;
    using state_tag = StateTag;
    static constexpr const char* _miyako_name = std::define_static_string(Name.view());
};

/// Collection of BindAction descriptors passed to compile_bt.
template <typename... Binds>
struct ActionBindings {};

/// Top-level pure C++29 BehaviorTree AST root.
template <typename Root>
struct BehaviorTree {
    using root_type = Root;
};

/// Pre-sized state bucket partition buffer for O(N) per-state dispatch: partition_by_state fills
/// it with each state's entities, contiguous per state. Allocate it at startup.
template <std::size_t NumStates, std::size_t MaxEntities>
struct alignas(64) StatePartitionScratch {
    static_assert(NumStates > 0, "NumStates must be positive");
    std::array<std::uint32_t, NumStates> counts{};
    std::array<std::uint32_t, NumStates + 1u> offsets{};
    std::array<std::uint32_t, NumStates> cursors{};
    static_assert(MaxEntities && MaxEntities <= std::numeric_limits<std::uint32_t>::max());
    hoshino::memory::slab<reisa::entity, reisa::error> sorted{};

    static reisa::result<StatePartitionScratch> open() noexcept {
        StatePartitionScratch scratch;
        scratch.sorted = decltype(sorted)::open(MaxEntities)??;
        scratch.sorted.ensure(MaxEntities)??;
        return scratch;
    }

    [[nodiscard]] std::span<const reisa::entity> entities_for(std::size_t state_idx) const noexcept {
        if (state_idx >= NumStates || !sorted.committed()) return {};
        const std::uint32_t b = offsets[state_idx];
        const std::uint32_t e = offsets[state_idx + 1u];
        return std::span<const reisa::entity>{sorted.data() + b, e - b};
    }
};

namespace bt::detail {

using namespace ::miyako::detail;

// The kernel takes column pointers of one run of rows (each_chunk) and loads them unaligned: a run may start anywhere in a chunk.
template <CmpOp Op>
[[gnu::always_inline]] inline void eval_simd_cmp(
    const float* __restrict src,
    float threshold,
    std::uint32_t bit_val,
    std::uint32_t* __restrict out_mask16) noexcept {
    constexpr int predicate = match (Op) -> int {
        case CmpOp::lt => _CMP_LT_OQ;
        case CmpOp::le => _CMP_LE_OQ;
        case CmpOp::gt => _CMP_GT_OQ;
        case CmpOp::ge => _CMP_GE_OQ;
    };
    const __m512 v = _mm512_loadu_ps(src);
    const __m512 t = _mm512_set1_ps(threshold);
    const __mmask16 km = _mm512_cmp_ps_mask(v, t, predicate);
    const __m512i cur = _mm512_loadu_si512(out_mask16);
    const __m512i bvec = _mm512_set1_epi32(static_cast<int>(bit_val));
    _mm512_storeu_si512(out_mask16, _mm512_mask_or_epi32(cur, km, cur, bvec));
}

// Trigger bits are a 32-bit TriggerMask (at most 32 conditions), so the guard masks are too.
struct SimdStateRule {
    std::uint32_t state_id{};
    std::uint32_t pos_mask{};
    std::uint32_t neg_mask{};
};

struct SimdCondDesc {
    std::size_t bit_index{};
    CmpOp op{};
    float threshold{};
};

template <class Events>
[[gnu::always_inline]] inline void push_changed(Events& events, const ::reisa::entity* __restrict ents,
                                                std::uint32_t changed) noexcept {
    while (changed != 0u) {
        const unsigned lane = static_cast<unsigned>(std::countr_zero(changed));
        changed &= (changed - 1u);
        events.mark_target(ents[lane]);
    }
}

template <std::uint32_t FallbackState, auto Rules, typename Events, typename ScalarTailFn>
[[=hoshino::hot]] [[gnu::noinline]] inline void run_eval_transitions_avx512(
    std::size_t n,
    const std::uint32_t* __restrict p_trig,
    const std::uint32_t* __restrict p_cur,
    std::uint32_t* __restrict p_next,
    const ::reisa::entity* __restrict p_ents,
    Events& events,
    ScalarTailFn&& scalar_tail) noexcept {
    constexpr std::size_t num_rules = Rules.size();
    std::size_t i = 0u;
    for (; i + 16u <= n; i += 16u) {
        const __m512i trig = _mm512_loadu_si512(p_trig + i);
        const __m512i cur  = _mm512_loadu_si512(p_cur + i);
        __m512i best = _mm512_set1_epi32(static_cast<int>(FallbackState));

        template for (constexpr auto Is : std::views::iota(0uz, std::size_t(num_rules))) {
            constexpr std::size_t rev = num_rules - 1u - Is;
            constexpr auto rule = Rules[rev];
            if constexpr (!(rev + 1u == num_rules && rule.pos_mask == 0u && rule.neg_mask == 0u)) {
                if constexpr (rule.pos_mask != 0u && rule.neg_mask == 0u &&
                              (rule.pos_mask & (rule.pos_mask - 1u)) == 0u) {
                    const __mmask16 km = _mm512_test_epi32_mask(
                        trig, _mm512_set1_epi32(static_cast<int>(rule.pos_mask)));
                    best = _mm512_mask_blend_epi32(
                        km, best, _mm512_set1_epi32(static_cast<int>(rule.state_id)));
                } else {
                    const __m512i pos_v = _mm512_set1_epi32(static_cast<int>(rule.pos_mask));
                    const __m512i neg_v = _mm512_set1_epi32(static_cast<int>(rule.neg_mask));
                    const __mmask16 kp = _mm512_cmpeq_epi32_mask(_mm512_and_si512(trig, pos_v), pos_v);
                    const __mmask16 kn = _mm512_testn_epi32_mask(trig, neg_v);
                    best = _mm512_mask_blend_epi32(
                        static_cast<__mmask16>(kp & kn),
                        best,
                        _mm512_set1_epi32(static_cast<int>(rule.state_id)));
                }
            }
        }

        _mm512_storeu_si512(p_next + i, best);
        const __mmask16 changed = _mm512_cmpneq_epi32_mask(best, cur);
        if (changed != 0u) [[unlikely]] {
            push_changed(events, p_ents + i, changed);
        }
    }
    scalar_tail(i, n, p_trig, p_cur, p_next, p_ents);
}

template <std::uint32_t FallbackState, auto Conds, auto Rules, typename Events, typename ScalarTailFn>
[[=hoshino::hot]] [[gnu::noinline]] inline void run_decide_avx512(
    std::size_t n,
    const std::array<const float*, Conds.size()>& ptrs,
    const std::uint32_t* __restrict p_cur,
    std::uint32_t* __restrict p_next,
    const ::reisa::entity* __restrict p_ents,
    Events& events,
    ScalarTailFn&& scalar_tail) noexcept {
    constexpr std::size_t num_conds = Conds.size();
    constexpr std::size_t num_rules = Rules.size();
    std::size_t i = 0u;
    for (; i + 16u <= n; i += 16u) {
        std::array<__mmask16, num_conds> kcond{};
        template for (constexpr auto CIs : std::views::iota(0uz, std::size_t(num_conds))) {
            constexpr auto c = Conds[CIs];
            constexpr int cmp_imm = match constexpr (c.op) -> int {
                case CmpOp::lt => _CMP_LT_OQ;
                case CmpOp::le => _CMP_LE_OQ;
                case CmpOp::gt => _CMP_GT_OQ;
                case CmpOp::ge => _CMP_GE_OQ;
            };
            kcond[CIs] = _mm512_cmp_ps_mask(
                _mm512_loadu_ps(ptrs[CIs] + i),
                _mm512_set1_ps(c.threshold),
                cmp_imm);
        }

        __m512i best = _mm512_set1_epi32(static_cast<int>(FallbackState));
        template for (constexpr auto RIs : std::views::iota(0uz, std::size_t(num_rules))) {
            constexpr std::size_t rev = num_rules - 1u - RIs;
            constexpr auto rule = Rules[rev];
            if constexpr (!(rev + 1u == num_rules && rule.pos_mask == 0u && rule.neg_mask == 0u)) {
                __mmask16 combined = static_cast<__mmask16>(0xFFFFu);
                template for (constexpr auto CIs : std::views::iota(0uz, std::size_t(num_conds))) {
                    constexpr std::uint32_t bit = std::uint32_t{1} << Conds[CIs].bit_index;
                    if constexpr ((rule.pos_mask & bit) != 0u) {
                        combined = static_cast<__mmask16>(combined & kcond[CIs]);
                    } else if constexpr ((rule.neg_mask & bit) != 0u) {
                        combined = static_cast<__mmask16>(combined & static_cast<__mmask16>(~kcond[CIs]));
                    }
                }
                best = _mm512_mask_blend_epi32(
                    combined,
                    best,
                    _mm512_set1_epi32(static_cast<int>(rule.state_id)));
            }
        }

        const __m512i cur = _mm512_loadu_si512(p_cur + i);
        _mm512_storeu_si512(p_next + i, best);
        const __mmask16 changed = _mm512_cmpneq_epi32_mask(best, cur);
        if (changed != 0u) [[unlikely]] {
            push_changed(events, p_ents + i, changed);
        }
    }
    scalar_tail(i, n, p_cur, p_next, p_ents);
}

consteval std::string upper_ident(std::string_view raw) {
    std::string out;
    out.reserve(raw.size() + 2u);
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (i > 0 && c >= 'A' && c <= 'Z' && raw[i - 1] >= 'a' && raw[i - 1] <= 'z') {
            out.push_back('_');
        }
        if (c >= 'a' && c <= 'z') {
            out.push_back(static_cast<char>(c - 'a' + 'A'));
        } else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    return out;
}

enum class TrackerKind : std::uint8_t {
    sequence_step,
    repeat_count,
    cooldown_ticks,
};

struct MemoryTrackerSpec {
    std::string field_name{};
    TrackerKind kind{};
    std::uint32_t param{};
};

struct ConditionSpec {
    std::string name{};
    std::string mask_const_name{};
    std::size_t bit_index{};
    std::meta::info pred_nttp{};
    bool is_simd_cmp{false};
    std::meta::info simd_comp_type{};
    std::meta::info simd_field_ptr{};
    CmpOp simd_op{};
    float simd_threshold{};
    CallableSig sig{};
};

struct GuardContext {
    static constexpr auto none=static_cast<std::size_t>(-1);
    std::uint32_t pos_mask{}, neg_mask{}; // trigger bits; register_condition caps them at 32
    std::size_t cooldown_tracker_idx=none, repeat_tracker_idx=none, memory_seq_tracker_idx=none;
    std::size_t memory_seq_step{};
    constexpr bool has_cooldown() const { return cooldown_tracker_idx!=none; }
    constexpr bool has_repeat() const { return repeat_tracker_idx!=none; }
    constexpr bool inside_memory_seq() const { return memory_seq_tracker_idx!=none; }
    constexpr bool unconditional() const { return !(pos_mask|neg_mask) && !has_cooldown() && !inside_memory_seq(); }
};

struct ActionSpec : GuardContext {
    std::string name{};
    std::string enum_ident{};
    bool has_inline_fn{};
    CallableSig inline_sig{};
    std::size_t memory_seq_next_state=none;
};

struct BtPlan {
    std::vector<ConditionSpec> conditions{};
    std::vector<ActionSpec> actions{};
    std::vector<MemoryTrackerSpec> memory_trackers{};
    bool has_unconditional_fallback{};
};

consteval std::size_t register_condition(BtPlan& plan, std::meta::info cond_t) {
    using namespace std::meta;
    const std::string cname = extract_static_str(cond_t, "_miyako_name");
    if (cname.empty()) {
        throw "miyako::Condition requires a non-empty name";
    }
    const auto args = template_arguments_of(cond_t);
    const info pred = args[1];

    for (const auto& existing : plan.conditions) {
        if (existing.name == cname) {
            if (existing.pred_nttp == pred) {
                return existing.bit_index;
            }
            throw std::define_static_string(std::format(
                "miyako::BehaviorTree contains two Conditions named {} with different predicates", cname));
        }
    }
    if (plan.conditions.size() >= 32u) {
        throw "miyako::BehaviorTree supports up to 32 unique conditions in 32-bit TriggerMask";
    }

    ConditionSpec cs{};
    cs.name = cname;
    cs.mask_const_name = upper_ident(cname);
    cs.bit_index = plan.conditions.size();
    cs.pred_nttp = pred;

    const info pred_t = remove_cvref(dealias(type_of(pred)));
    if (has_template_arguments(pred_t) && template_of(pred_t) == ^^SimdCmp) {
        const auto sargs = template_arguments_of(pred_t);
        cs.is_simd_cmp = true;
        cs.simd_field_ptr = sargs[0];
        cs.simd_op = extract<CmpOp>(sargs[1]);
        cs.simd_threshold = extract<float>(sargs[2]);
        for (info m : static_data_members_of(pred_t, access_context::unchecked())) {
            if (has_identifier(m) && identifier_of(m) == "_miyako_owner") {
                cs.simd_comp_type = dealias(extract<info>(constant_of(m)));
                break;
            }
        }
        if (cs.simd_comp_type == info{}) {
            throw "miyako::SimdCmp failed to resolve owner component type";
        }
        cs.sig.params.push_back({cs.simd_comp_type});
        cs.sig.return_type = ^^bool;
    } else {
        cs.sig = inspect_callable(pred);
    }

    plan.conditions.push_back(std::move(cs));
    return plan.conditions.back().bit_index;
}

// A Condition under any number of Inverters: the Condition and whether an odd number of them
// invert it, or a null info when `node` is not such a chain (it is then walked as a node, and an
// Inverter over anything else is rejected there).
struct guard_leaf {
    std::meta::info condition{};
    bool inverted{};
};
consteval guard_leaf unwrap_guard(std::meta::info node) {
    using namespace std::meta;
    guard_leaf out{};
    for (node = remove_cvref(dealias(node)); has_template_arguments(node);) {
        const info t = template_of(node);
        if (t == ^^Condition) {
            out.condition = node;
            return out;
        }
        if (t != ^^Inverter || template_arguments_of(node).size() != 1u) break;
        out.inverted = !out.inverted;
        node = remove_cvref(dealias(template_arguments_of(node)[0]));
    }
    return {};
}

consteval void walk_bt_node(BtPlan& plan, std::meta::info raw_node, GuardContext ctx, bool is_rightmost_fallback) {
    using namespace std::meta;
    const info node = remove_cvref(dealias(raw_node));
    if (!has_template_arguments(node)) {
        throw "miyako::BehaviorTree node must be a DSL template specialization";
    }
    const info tmpl = template_of(node);
    const auto args = template_arguments_of(node);

    if (tmpl == ^^Condition || tmpl == ^^Inverter) {
        auto guard=unwrap_guard(node);
        if(guard.condition==info{}) throw "miyako::Inverter wraps a Condition (or another Inverter)";
        register_condition(plan,guard.condition);
        return;
    }

    if (tmpl == ^^Action) {
        const std::string aname = extract_static_str(node, "_miyako_name");
        if (aname.empty()) {
            throw "miyako::Action requires a non-empty name";
        }
        for (const auto& existing : plan.actions) {
            if (existing.name == aname) {
                throw std::define_static_string(std::format(
                    "miyako::BehaviorTree requires unique Action state names; {} appears twice", aname));
            }
        }
        ActionSpec as{ctx};
        as.name = aname;
        as.enum_ident = sanitize_ident(aname, 'N');
        const info fn_nttp = args[1];
        const info fn_t = remove_cvref(dealias(type_of(fn_nttp)));
        if (fn_nttp != reflect_constant(nullptr) && fn_t != dealias(^^std::nullptr_t)) {
            as.has_inline_fn = true;
            as.inline_sig = inspect_callable(fn_nttp);
        }
        if (is_rightmost_fallback && ctx.unconditional()) plan.has_unconditional_fallback=true;
        plan.actions.push_back(std::move(as));
        return;
    }

    if (tmpl == ^^Succeeder) {
        if (args.size() != 1u) throw "miyako::Succeeder requires 1 child";
        return walk_bt_node(plan, args[0], ctx, is_rightmost_fallback);
    }

    if (tmpl == ^^Repeat || tmpl == ^^Cooldown) {
        const bool repeat=tmpl==^^Repeat;
        const auto count=repeat ? extract<std::size_t>(args[0]) : extract<std::uint32_t>(args[0]);
        if (!count) throw repeat ? "miyako::Repeat count must be positive" : "miyako::Cooldown ticks must be positive";
        if (count>std::numeric_limits<std::uint32_t>::max()) throw "miyako::Repeat exceeds its counter";
        const auto index=plan.memory_trackers.size();
        (repeat ? ctx.repeat_tracker_idx : ctx.cooldown_tracker_idx)=index;
        plan.memory_trackers.push_back({(repeat ? "rep_" : "cd_")+std::to_string(index),
            repeat ? TrackerKind::repeat_count : TrackerKind::cooldown_ticks, static_cast<std::uint32_t>(count)});
        return walk_bt_node(plan,args[1],ctx,is_rightmost_fallback);
    }

    if (tmpl == ^^Selector || tmpl == ^^Sequence || tmpl == ^^MemorySequence) {
        const bool sequence=tmpl!=^^Selector, memory=tmpl==^^MemorySequence;
        if (args.empty()) throw memory ? "miyako::MemorySequence must have at least one child" :
            sequence ? "miyako::Sequence must have at least one child" : "miyako::Selector must have at least one child";
        if(memory) {
            if(ctx.inside_memory_seq()) throw "miyako: nested MemorySequence requires independent progress";
            ctx.memory_seq_tracker_idx=plan.memory_trackers.size();
            plan.memory_trackers.push_back({"seq_"+std::to_string(ctx.memory_seq_tracker_idx),TrackerKind::sequence_step});
        }
        // Guards constrain later siblings only in sequences. A selector's
        // children each inherit the same outer context.
        const auto first=plan.actions.size();
        std::size_t previous=first;
        for(std::size_t i=0;i<args.size();++i) {
            auto child=remove_cvref(dealias(args[i]));
            if(sequence) {
                if(!has_template_arguments(child)) throw "miyako::Sequence child must be a DSL node";
                if(auto g=unwrap_guard(child); g.condition!=info{}) {
                    (g.inverted ? ctx.neg_mask : ctx.pos_mask) |= std::uint32_t{1}<<register_condition(plan,g.condition);
                    continue;
                }
            }
            const auto start=plan.actions.size();
            walk_bt_node(plan,child,ctx,!memory && is_rightmost_fallback && i+1==args.size());
            if(memory) {
                if(start==plan.actions.size()) throw "miyako: memory step requires an action";
                for(auto k=previous;k<start;++k) plan.actions[k].memory_seq_next_state=start;
                previous=start;
                ++ctx.memory_seq_step;
            }
        }
        if(memory && first==plan.actions.size()) throw "miyako: MemorySequence requires an action";
        return;
    }

    if (tmpl == ^^Parallel)
        throw "miyako::Parallel requires unsupported multi-action execution";

    throw "miyako::BehaviorTree encountered unsupported node type";
}

consteval BtPlan flatten_bt_plan(std::meta::info raw_tree) {
    using namespace std::meta;
    const info tree_t = remove_cvref(dealias(raw_tree));
    if (!has_template_arguments(tree_t) || template_of(tree_t) != ^^BehaviorTree) {
        throw "miyako: expected miyako::BehaviorTree<Root>";
    }
    const info root = template_arguments_of(tree_t)[0];
    BtPlan plan{};
    walk_bt_node(plan, root, GuardContext{}, true);
    if (plan.actions.empty()) {
        throw "miyako::BehaviorTree must contain at least one Action leaf";
    }
    return plan;
}

struct ActionBindingSpec {
    std::string name{};
    std::meta::info target_group{};
    std::meta::info state_tag{};
    bool has_state_tag{false};
    CallableSig sig{};
    std::vector<std::meta::info> reads{};
    std::vector<std::meta::info> writes{};
};

consteval std::vector<ActionBindingSpec> parse_action_bindings(std::meta::info raw_bindings) {
    using namespace std::meta;
    std::vector<ActionBindingSpec> out;
    if (raw_bindings == info{}) return out;
    const info bt = remove_cvref(dealias(raw_bindings));
    if (!has_template_arguments(bt) || template_of(bt) != ^^ActionBindings) {
        throw "miyako: bindings argument must be miyako::ActionBindings<...>";
    }
    for (info b_raw : template_arguments_of(bt)) {
        const info b = remove_cvref(dealias(b_raw));
        if (!has_template_arguments(b) || template_of(b) != ^^BindAction) {
            throw "miyako::ActionBindings entries must be miyako::BindAction<Name, Group, Fn[, Tag]>";
        }
        const auto args = template_arguments_of(b);
        ActionBindingSpec spec{};
        spec.name = extract_static_str(b, "_miyako_name");
        spec.target_group = dealias(args[1]);
        spec.sig = inspect_callable(args[2]);
        collect_sig_rw(spec.sig, spec.reads, spec.writes);
        if (args.size() >= 4u) {
            const info st = dealias(args[3]);
            if (st != ^^void) {
                spec.has_state_tag = true;
                spec.state_tag = st;
            }
        }
        out.push_back(std::move(spec));
    }
    return out;
}

consteval std::size_t first_shadowed(const BtPlan& plan) {
    // Subtract higher-priority guard cubes. A stateful predecessor can
    // shadow a leaf only when the leaf implies its availability.
    struct cube { std::uint32_t yes, no; };
    for (std::size_t i = 0; i < plan.actions.size(); ++i) {
        const auto &a = plan.actions[i];
        if (a.pos_mask & a.neg_mask) return i;
        std::vector<cube> remaining{{a.pos_mask, a.neg_mask}};
        for (std::size_t j = 0; j < i; ++j) {
            const auto &b = plan.actions[j];
            if (b.has_cooldown() && (!a.has_cooldown() || a.cooldown_tracker_idx != b.cooldown_tracker_idx)) continue;
            if (b.inside_memory_seq() && (!a.inside_memory_seq() || b.memory_seq_tracker_idx != a.memory_seq_tracker_idx ||
                                        b.memory_seq_step != a.memory_seq_step)) continue;
            std::vector<cube> next;
            for (auto part : remaining) {
                if ((part.yes & b.neg_mask) || (part.no & b.pos_mask)) {
                    next.push_back(part);
                    continue;
                }
                auto unknown = (b.pos_mask | b.neg_mask) & ~(part.yes | part.no);
                while (unknown) {
                    const auto bit = unknown & -unknown;
                    unknown ^= bit;
                    auto outside = part;
                    (b.pos_mask & bit ? outside.no : outside.yes) |= bit;
                    next.push_back(outside);
                    if (next.size() > 4096) throw "miyako: guard analysis exceeds 4096 regions";
                    (b.pos_mask & bit ? part.yes : part.no) |= bit;
                }
            }
            if (next.empty()) return i;
            remaining = std::move(next);
        }
    }
    return plan.actions.size();
}

consteval bool bt_plan_all_reachable(const BtPlan& plan) {
    return !plan.actions.empty() && first_shadowed(plan)==plan.actions.size();
}

consteval std::meta::token_sequence emit_cond_eval_expr(const ConditionSpec& c) {
    return predicate_call(c.sig, c.pred_nttp);
}

consteval std::meta::token_sequence build_bt_tokens(std::meta::info tree_type,
                                                    std::meta::info world_type,
                                                    std::meta::info perception_group_type,
                                                    std::meta::info bindings_type,
                                                    std::meta::info ai_state, std::meta::info trigger, std::meta::info queue_type,
                                                    std::meta::info memory_type) {
    using namespace std::meta;
    const BtPlan plan = flatten_bt_plan(tree_type);
    const auto shadowed = first_shadowed(plan);
    if (shadowed != plan.actions.size()) {
        const auto diagnostic = str_lit("miyako: unreachable action " + plan.actions[shadowed].name +
                                        " at flattened index " + std::to_string(shadowed));
        return ^^{ static_assert(false, $diagnostic); };
    }
    if(!plan.has_unconditional_fallback)
        throw "miyako: end the tree with an unconditional fallback action";
    const auto bindings = parse_action_bindings(bindings_type);

    const std::size_t n_actions = plan.actions.size();
    const std::size_t n_conds = plan.conditions.size();
    ai_state=dealias(ai_state);
    queue_type=dealias(queue_type);
    const auto state_var=id(identifier_of(ai_state));
    const auto state_col=id("_c_",identifier_of(ai_state));
    trigger=dealias(trigger);
    const auto trigger_col=id("_c_",identifier_of(trigger));
    const auto trigger_var=id(identifier_of(trigger));
    const info pgroup = dealias(perception_group_type);
    // A purely reactive tree's AiMemory is empty: it has nothing to bind.
    const bool has_mem = (memory_type != (^^void)) && !plan.memory_trackers.empty();
    if (!plan.memory_trackers.empty() && !has_mem)
        throw "miyako::compile_bt stateful trees require MemoryComp";
    const info mem_t = has_mem ? dealias(memory_type) : info{};
    if (has_mem && !has_identifier(mem_t)) {
        throw "miyako::compile_bt MemoryComp must be a named reisa component struct";
    }
    if (has_mem) {
        const auto fields = nonstatic_data_members_of(mem_t, access_context::unchecked());
        for (const auto& tracker : plan.memory_trackers) {
            bool found = false;
            for (info f : fields)
                if (identifier_of(f) == tracker.field_name && dealias(type_of(f)) == dealias(^^std::uint32_t))
                    found = true;
            if (!found) throw "miyako::compile_bt incompatible MemoryComp tracker";
        }
    }
    auto push_unique = [](std::vector<info>& v, info t) {
        if (!contains_type(v, t)) v.push_back(dealias(t));
    };

    // Match every Action in tree to inline Fn or ActionBindings entry.
    struct ResolvedAction {
        const ActionSpec* spec{nullptr};
        std::meta::info group_type{};
        std::meta::info state_tag{};
        bool has_state_tag{false};
        CallableSig sig{};
        std::vector<std::meta::info> reads{};
        std::vector<std::meta::info> writes{};
    };
    std::vector<ResolvedAction> resolved(n_actions);
    for (std::size_t i = 0; i < n_actions; ++i) {
        const auto& a = plan.actions[i];
        resolved[i].spec = &a;
        bool matched = false;
        for (const auto& b : bindings) {
            if (b.name == a.name) {
                resolved[i].group_type = b.target_group;
                resolved[i].state_tag = b.state_tag;
                resolved[i].has_state_tag = b.has_state_tag;
                resolved[i].sig = b.sig;
                resolved[i].reads = b.reads;
                resolved[i].writes = b.writes;
                matched = true;
                break;
            }
        }
        if (!matched) {
            resolved[i].group_type = pgroup;
            if (a.has_inline_fn) {
                resolved[i].sig = a.inline_sig;
                collect_sig_rw(a.inline_sig, resolved[i].reads, resolved[i].writes);
            }
        }
    }

    bool uses_lambda = false;
    for (const auto& c : plan.conditions) {
        if (!c.is_simd_cmp && c.sig.is_lambda_obj) uses_lambda = true;
    }
    for (const auto& ra : resolved) {
        if (ra.sig.is_lambda_obj) uses_lambda = true;
    }
    const token_sequence fn_qual = function_qualifier(uses_lambda);

    std::vector<token_sequence> trig_consts;
    token_sequence cond_eval_body;  // per entity (any predicate)
    token_sequence simd_cond_eval;  // per run of rows (SimdCmp only)
    token_sequence soa_checks;      // the bulk kernels need soa columns
    std::vector<info> cond_reads, cond_writes, simd_owners;
    bool all_conds_simd_cmp = n_conds > 0;
    for (const auto& c : plan.conditions) {
        const auto mask_id = id(c.mask_const_name);
        const auto bit_val = reflect_constant(static_cast<std::uint32_t>(1u) << c.bit_index);
        trig_consts.push_back(^^{
            static constexpr ::std::uint32_t $mask_id = ($bit_val);
        });
        if (c.is_simd_cmp) {
            const info owner = dealias(c.simd_comp_type);
            if (!has_identifier(owner)) throw "miyako::SimdCmp fields must belong to named components";
            push_unique(simd_owners, owner);
            push_unique(cond_reads, owner);
            const auto owner_id = id(identifier_of(owner));
            const auto col = id("_c_", identifier_of(owner));
            const auto fptr = c.simd_field_ptr;
            const auto thresh_tok = reflect_constant(c.simd_threshold);
            const auto op_tok = reflect_constant(c.simd_op);
            const auto simd_fn = ^^{ ::miyako::bt::detail::eval_simd_cmp<($op_tok)> };
            const auto pred = c.pred_nttp;
            simd_cond_eval += ^^{
                {
                    const float* __restrict _src = $col.[: ::miyako::detail::column_of<decltype($col), ($fptr)>() :].p;
                    ::std::size_t _base = 0u;
                    for (; _base + 16u <= _n; _base += 16u) {
                        $simd_fn(_src + _base, ($thresh_tok), ($bit_val), _p_trig + _base);
                    }
                    for (; _base < _n; ++_base) {
                        $owner _probe{};
                        _probe.[: ::miyako::detail::member_of<($fptr)>() :] = _src[_base];
                        if ((${pred})(_probe)) _p_trig[_base] |= ($bit_val);
                    }
                }
            };
            cond_eval_body += ^^{
                if ((${pred})($owner_id)) { _mask |= ($bit_val); }
            };
        } else {
            all_conds_simd_cmp = false;
            collect_sig_rw(c.sig, cond_reads, cond_writes);
            const token_sequence expr = emit_cond_eval_expr(c);
            cond_eval_body += ^^{
                if ($expr) { _mask |= ($bit_val); }
            };
        }
    }
    for (info owner : simd_owners) {
        soa_checks += ^^{
            static_assert(::miyako::detail::is_soa<$world_type, $owner>(),
                          "miyako: SimdCmp kernels load whole columns; store this component soa ([[=reisa::soa{}]])");
        };
    }

    token_sequence phase1_fn;
    if (all_conds_simd_cmp) {
        const EachTerms ct = each_terms(pgroup, simd_owners, {trigger}, pass_form::chunk);
        const auto terms = ct.terms;
        const auto params = ct.params;
        phase1_fn = ^^{
            [[gnu::noinline]] $fn_qual void eval_conditions($world_type& reg) noexcept {
                $soa_checks
                reg.template query<$terms>().each_chunk([&]($params, ::std::size_t _n) {
                    ::std::uint32_t* __restrict _p_trig = $trigger_col.bits.p;
                    for (::std::size_t _i = 0u; _i < _n; ++_i) _p_trig[_i] = 0u;
                    $simd_cond_eval
                });
            }
        };
    } else {
        std::vector<info> w = cond_writes;
        push_unique(w, trigger);
        const token_sequence pass = emit_each(pgroup, cond_reads, w, ^^{ reg }, ^^{
            (void)entity;
            ::std::uint32_t _mask = 0u;
            $cond_eval_body
            $trigger_var.bits = _mask;
        });
        phase1_fn = ^^{
            [[gnu::noinline]] $fn_qual void eval_conditions($world_type& reg) noexcept {
                $pass
            }
        };
    }

    token_sequence cooldown_step = ^^{};
    token_sequence mem_bind = ^^{};
    if (has_mem) {
        const auto mem_id = id(identifier_of(mem_t));
        mem_bind = ^^{ auto& mem = $mem_id; (void)mem; };
        for (const auto& mt : plan.memory_trackers) {
            if (mt.kind == TrackerKind::cooldown_ticks) {
                const auto f = id(mt.field_name);
                cooldown_step += ^^{
                    if (mem.$f > 0u) --mem.$f;
                };
            }
        }
    }

    std::vector<token_sequence> fused_action_arms;
    std::vector<state_entry> table;
    std::vector<token_sequence> state_tasks;
    std::vector<token_sequence> task_refs_lb;
    std::vector<token_sequence> tag_migrate_remove;
    std::vector<token_sequence> tag_migrate_add;
    std::vector<token_sequence> dedicated_task_calls;
    token_sequence dedicated_timer = ^^{ false };
    bool has_dedicated_timer = false;
    std::vector<info> fused_reads, fused_writes{ai_state};
    if (has_mem) push_unique(fused_writes, mem_t);

    for (std::size_t i = 0; i < n_actions; ++i) {
        const auto& ra = resolved[i];
        const auto& a = *ra.spec;
        const auto s_ident = id(a.enum_ident);
        const auto s_idx_tok = reflect_constant(static_cast<std::uint32_t>(i));
        const auto sys_name = id("sys_", sanitize_ident(a.name, 'N'));

        table.push_back({a.enum_ident, a.name});
        task_refs_lb.push_back(^^{ ^^$sys_name });

        const bool is_dedicated_group = (dealias(ra.group_type) != pgroup);
        const bool needs_ret = has_mem && (a.has_repeat() || a.has_cooldown() || a.inside_memory_seq());
        // Such a task runs without a current_state check: only the group's state tag keeps it to
        // the entities in this action's state. Without one it would run on every entity.
        if (is_dedicated_group && !needs_ret &&
            (!ra.has_state_tag || !contains_type(group_members(ra.group_type), ra.state_tag))) {
            const auto diagnostic = str_lit("miyako: action " + a.name +
                                            " binds its own group, so it needs a state tag in that group "
                                            "(BindAction<Name, group<Tag, ...>, Fn, Tag>)");
            return ^^{ static_assert(false, $diagnostic); };
        }
        if (is_dedicated_group && !needs_ret) {
            has_dedicated_timer = true;
            dedicated_timer += ^^{ || $state_var.current_state == ($s_idx_tok) };
        }
        token_sequence ret_tok;
        token_sequence action_body = ^^{};
        if (ra.sig.callable_info != info{}) {
            action_body = emit_callable_invoke(ra.sig, i, ^^{ dt }, needs_ret ? &ret_tok : nullptr);
        } else if (needs_ret) {
            ret_tok = ^^{ ::miyako::Status::running };
        }
        token_sequence post_mem = ^^{};
        if (needs_ret) {
            token_sequence on_complete = ^^{};
            if (a.has_cooldown() && (!a.inside_memory_seq() || a.memory_seq_next_state == static_cast<std::size_t>(-1))) {
                const auto cdf = id(plan.memory_trackers[a.cooldown_tracker_idx].field_name);
                const auto cd_val = reflect_constant(plan.memory_trackers[a.cooldown_tracker_idx].param);
                on_complete += ^^{ mem.$cdf = ($cd_val); };
            }
            if (a.inside_memory_seq()) {
                const auto seqf = id(plan.memory_trackers[a.memory_seq_tracker_idx].field_name);
                if (a.memory_seq_next_state != static_cast<std::size_t>(-1)) {
                    const auto next_s = reflect_constant(static_cast<std::uint32_t>(a.memory_seq_next_state));
                    const auto next_step = reflect_constant(static_cast<std::uint32_t>(a.memory_seq_step + 1u));
                    on_complete += ^^{
                        mem.$seqf = ($next_step);
                        $state_var.next_state = ($next_s);
                        _miyako_events.mark_target(entity);
                    };
                } else {
                    on_complete += ^^{ mem.$seqf = 0u; };
                }
            }
            if (a.has_repeat()) {
                const auto repf = id(plan.memory_trackers[a.repeat_tracker_idx].field_name);
                const auto rep_lim = reflect_constant(plan.memory_trackers[a.repeat_tracker_idx].param);
                post_mem += ^^{
                    if ($ret_tok == ::miyako::Status::success) {
                        ++mem.$repf;
                        if (mem.$repf >= ($rep_lim)) {
                            mem.$repf = 0u;
                            $on_complete
                        }
                    } else if ($ret_tok == ::miyako::Status::failure) {
                        mem.$repf = 0u;
                    }
                };
            } else {
                post_mem += ^^{
                    if ($ret_tok == ::miyako::Status::success) {
                        $on_complete
                    }
                };
            }
            if (a.inside_memory_seq()) {
                const auto seqf = id(plan.memory_trackers[a.memory_seq_tracker_idx].field_name);
                post_mem += ^^{
                    if ($ret_tok == ::miyako::Status::failure) {
                        mem.$seqf = 0u;
                    }
                };
            }
        }
        std::vector<token_sequence> fused_body;
        if (!is_dedicated_group) fused_body.push_back(^^{ $action_body $post_mem });
        if (!is_dedicated_group || !needs_ret) fused_body.push_back(^^{ $state_var.state_ticks += 1u; });
        fused_action_arms.push_back(^^{ case AiStateId::$s_ident => { ${fused_body...; ^^{}} } });

        auto writes = ra.writes;
        auto members = group_members(ra.group_type);
        if (!is_dedicated_group || needs_ret) {
            push_unique(writes, ai_state);
            push_unique(members, ai_state);
        }
        token_sequence extra_param, extra_arg, setup, bind;
        if (needs_ret) {
            push_unique(members, mem_t);
            push_unique(writes, mem_t);
            bind = mem_bind;
            // Only sequence advancement emits events. The world argument makes
            // this task exclusive, protecting the shared transition stream.
            if (a.inside_memory_seq() && a.memory_seq_next_state != static_cast<std::size_t>(-1)) {
                extra_param = ^^{ , $world_type& reg };
                extra_arg = ^^{ , reg };
                setup = ^^{ auto& _miyako_events = reg.template events<$queue_type>(); };
            }
        }
        if (!is_dedicated_group) {
            for (info r : ra.reads) push_unique(fused_reads, r);
            for (info x : ra.writes) push_unique(fused_writes, x);
        }
        const auto task_group = substitute(^^::miyako::group, members);
        const EachTerms et = each_terms(task_group, ra.reads, writes);
        const auto terms = et.terms;
        const auto params = et.params;
        const auto resources=et.inputs;
        token_sequence task_body = action_body;
        if (!is_dedicated_group || needs_ret) {
            task_body = ^^{
                if ($state_var.current_state == ($s_idx_tok)) {
                    $bind
                    $action_body
                    $post_mem
                    $state_var.state_ticks += 1u;
                }
            };
        }
        state_tasks.push_back(^^{
            $fn_qual void $sys_name(::reisa::query<$world_type, $terms> q, const ::miyako::tick_dt& _miyako_dt $resources $extra_param) {
                const float dt = _miyako_dt.seconds;
                $setup
                q.each([&]($params) {
                    (void)entity;
                    $task_body
                });
                (void)dt;
            }
        });
        if (is_dedicated_group) {
            const auto resource_args=et.arguments;
            dedicated_task_calls.push_back(^^{
                $sys_name(reg.template query<$terms>(), ::miyako::tick_dt{dt} $resource_args $extra_arg);
            });
        }

        if (ra.has_state_tag) {
            const info stag = ra.state_tag;
            tag_migrate_remove.push_back(^^{
                case AiStateId::$s_ident => {
                    if (reg.template has<$stag>(e)) reg.template remove<$stag>(e)??;
                }
            });
            tag_migrate_add.push_back(^^{
                case AiStateId::$s_ident => {
                    if (!reg.template has<$stag>(e)) reg.template insert<$stag>(e, $stag{})??;
                }
            });
        } else {
            tag_migrate_remove.push_back(^^{ case AiStateId::$s_ident => {} });
            tag_migrate_add.push_back(^^{ case AiStateId::$s_ident => {} });
        }
    }

    std::vector<token_sequence> match_arms;
    const auto fallback_ident = id(plan.actions.back().enum_ident);
    for (std::size_t idx = 0; idx < n_actions; ++idx) {
        const auto& a = plan.actions[idx];
        const auto target_ident = id(a.enum_ident);
        const auto pos_tok = reflect_constant(a.pos_mask);
        const auto neg_tok = reflect_constant(a.neg_mask);

        if (a.unconditional()) {
            // Unconditional arm (must cover remaining cases and end the match).
            match_arms.push_back(^^{
                case _ => AiStateId::$target_ident;
            });
            break;
        }

        token_sequence guard_expr = ^^{ ((_m & ($pos_tok)) == ($pos_tok)) && ((_m & ($neg_tok)) == 0u) };
        if (a.has_cooldown() && has_mem) {
            const auto cd_field = id(plan.memory_trackers[a.cooldown_tracker_idx].field_name);
            guard_expr += ^^{ && (mem.$cd_field == 0u) };
        }
        if (a.inside_memory_seq() && has_mem) {
            const auto seq_field = id(plan.memory_trackers[a.memory_seq_tracker_idx].field_name);
            const auto step_tok = reflect_constant(static_cast<std::uint32_t>(a.memory_seq_step));
            guard_expr += ^^{ && (mem.$seq_field == ($step_tok)) };
        }

        match_arms.push_back(^^{
            case [_, auto _m] if ($guard_expr) => AiStateId::$target_ident;
        });

        if (idx + 1u == n_actions) {
            match_arms.push_back(^^{
                case _ => AiStateId::$fallback_ident;
            });
        }
    }

    std::vector<token_sequence> rule_lb;
    for (std::size_t i = 0; i < n_actions; ++i) {
        const auto& a = plan.actions[i];
        const auto sid_t = reflect_constant(static_cast<std::uint32_t>(i));
        const auto pos_t = reflect_constant(a.pos_mask);
        const auto neg_t = reflect_constant(a.neg_mask);
        rule_lb.push_back(^^{ ::miyako::bt::detail::SimdStateRule{ ($sid_t), ($pos_t), ($neg_t) } });
    }
    const token_sequence rule_list = ^^{ ${rule_lb...} };
    const auto fb_idx_tok = reflect_constant(static_cast<std::uint32_t>(n_actions - 1u));
    const auto n_tok = reflect_constant(n_actions);
    const auto nc_tok = reflect_constant(n_conds);

    token_sequence simd_decision_fn;
    if (plan.memory_trackers.empty()) {
        const EachTerms ct = each_terms(pgroup, {trigger}, {ai_state}, pass_form::chunk);
        const auto terms = ct.terms;
        const auto params = ct.params;
        simd_decision_fn = ^^{
            inline constexpr ::std::array<::miyako::bt::detail::SimdStateRule, ($n_tok)> _miyako_simd_rules = {
                $rule_list
            };

            [[gnu::noinline]] $fn_qual void eval_transitions_avx512($world_type& reg) noexcept {
                auto& _miyako_events = reg.template events<$queue_type>();
                reg.template query<$terms>().each_chunk([&](const ::reisa::entity* _ents, $params, ::std::size_t _n) {
                    ::miyako::bt::detail::run_eval_transitions_avx512<($fb_idx_tok), _miyako_simd_rules>(
                        _n, $trigger_col.bits.p, $state_col.current_state.p, $state_col.next_state.p, _ents,
                        _miyako_events,
                        [&](::std::size_t _i, ::std::size_t _cnt,
                            const ::std::uint32_t* __restrict _p_trig,
                            const ::std::uint32_t* __restrict _p_cur,
                            ::std::uint32_t* __restrict _p_next,
                            const ::reisa::entity* __restrict _p_ents) noexcept {
                            for (; _i < _cnt; ++_i) {
                                const AiStateId cur_st = static_cast<AiStateId>(_p_cur[_i]);
                                const ::std::uint32_t trig = _p_trig[_i];
                                const AiStateId next_st = match (cur_st, trig) -> AiStateId {
                                    ${match_arms...; ^^{}}
                                };
                                const ::std::uint32_t nr = static_cast<::std::uint32_t>(next_st);
                                _p_next[_i] = nr;
                                if (nr != _p_cur[_i]) {
                                    _miyako_events.mark_target(_p_ents[_i]);
                                }
                            }
                        });
                });
            }
        };
    }

    // Fused 16-wide Phase 1 + Phase 2 kernel when all conditions are SimdCmp and the tree is pure
    // reactive.
    token_sequence fused_simd_decision_fn;
    if (plan.memory_trackers.empty() && all_conds_simd_cmp) {
        std::vector<token_sequence> cond_desc_lb;
        std::vector<token_sequence> ptr_expr_lb;
        std::vector<token_sequence> scalar_tail_trig;
        for (std::size_t k = 0; k < plan.conditions.size(); ++k) {
            const auto& c = plan.conditions[k];
            const info owner = dealias(c.simd_comp_type);
            const auto col = id("_c_", identifier_of(owner));
            const auto fptr = c.simd_field_ptr;
            const auto bit_idx_tok = reflect_constant(c.bit_index);
            const auto op_tok = reflect_constant(c.simd_op);
            const auto thresh_tok = reflect_constant(c.simd_threshold);
            const auto bit_tok = reflect_constant(static_cast<std::uint32_t>(1u) << c.bit_index);
            const auto k_tok = reflect_constant(k);
            const auto pred = c.pred_nttp;
            cond_desc_lb.push_back(^^{
                ::miyako::bt::detail::SimdCondDesc{ ($bit_idx_tok), ($op_tok), ($thresh_tok) }
            });
            ptr_expr_lb.push_back(^^{
                static_cast<const float*>($col.[: ::miyako::detail::column_of<decltype($col), ($fptr)>() :].p)
            });
            scalar_tail_trig.push_back(^^{
                {
                    $owner _probe{};
                    _probe.[: ::miyako::detail::member_of<($fptr)>() :] = _ptrs[($k_tok)][_i];
                    if ((${pred})(_probe)) trig |= ($bit_tok);
                }
            });
        }
        const token_sequence cond_desc_list = ^^{ ${cond_desc_lb...} };
        const token_sequence ptr_expr_list = ^^{ ${ptr_expr_lb...} };
        const EachTerms ct = each_terms(pgroup, simd_owners, {ai_state}, pass_form::chunk);
        const auto terms = ct.terms;
        const auto params = ct.params;

        fused_simd_decision_fn = ^^{
            inline constexpr ::std::array<::miyako::bt::detail::SimdCondDesc, ($nc_tok)> _miyako_simd_conds = {
                $cond_desc_list
            };

            [[gnu::noinline]] $fn_qual void decide_avx512($world_type& reg) noexcept {
                $soa_checks
                auto& _miyako_events = reg.template events<$queue_type>();
                reg.template query<$terms>().each_chunk([&](const ::reisa::entity* _ents, $params, ::std::size_t _n) {
                    const ::std::array<const float*, ($nc_tok)> _ptrs = { $ptr_expr_list };
                    ::miyako::bt::detail::run_decide_avx512<($fb_idx_tok), _miyako_simd_conds, _miyako_simd_rules>(
                        _n, _ptrs, $state_col.current_state.p, $state_col.next_state.p, _ents, _miyako_events,
                        [&](::std::size_t _i, ::std::size_t _cnt,
                            const ::std::uint32_t* __restrict _p_cur,
                            ::std::uint32_t* __restrict _p_next,
                            const ::reisa::entity* __restrict _p_ents) noexcept {
                            for (; _i < _cnt; ++_i) {
                                const AiStateId cur_st = static_cast<AiStateId>(_p_cur[_i]);
                                ::std::uint32_t trig = 0u;
                                ${scalar_tail_trig...; ^^{}}
                                const AiStateId next_st = match (cur_st, trig) -> AiStateId {
                                    ${match_arms...; ^^{}}
                                };
                                const ::std::uint32_t nr = static_cast<::std::uint32_t>(next_st);
                                _p_next[_i] = nr;
                                if (nr != _p_cur[_i]) {
                                    _miyako_events.mark_target(_p_ents[_i]);
                                }
                            }
                        });
                });
            }
        };
    }

    std::vector<info> trans_reads{trigger}, trans_writes{ai_state};
    if (has_mem) push_unique(trans_writes, mem_t);
    const token_sequence mem_arg_decl = has_mem ? ^^{ , const $mem_t& mem } : ^^{};
    const token_sequence mem_arg = has_mem ? ^^{ , mem } : ^^{};
    const token_sequence mem_unused = has_mem ? ^^{ (void)mem; } : ^^{};
    auto transition_pass = [&](token_sequence publish) {
        return emit_each(pgroup, trans_reads, trans_writes, ^^{ reg }, ^^{
            $mem_bind
            $cooldown_step
            const ::std::uint32_t cur_raw = $state_var.current_state;
            const AiStateId cur_st = cur_raw < ($n_tok)
                ? static_cast<AiStateId>(cur_raw)
                : AiStateId::$fallback_ident;
            const ::std::uint32_t trig = $trigger_var.bits;
            const AiStateId next_st = _miyako_match_next_state(cur_st, trig $mem_arg);
            const ::std::uint32_t next_raw = static_cast<::std::uint32_t>(next_st);
            $state_var.next_state = next_raw;
            if (next_raw != cur_raw) {
                $publish
            }
        });
    };
    const auto trans_pass = transition_pass(^^{ _miyako_events.mark_target(entity); });
    // Only a reactive, tag-free tree has no action-generated transitions.
    // Preserve both ordered drains for sequence steps and for observers.
    token_sequence decide_and_commit = ^^{
        eval_transitions(reg);
        commit_transitions(reg, tick, trace)??;
    };
    if (!has_mem && std::ranges::none_of(resolved, [](const auto& a){ return a.has_state_tag; })) {
        const auto direct = transition_pass(^^{
            (void)entity;
            $state_var.current_state = next_raw;
            $state_var.state_ticks = 0u;
        });
        decide_and_commit = ^^{
            if (!trace && reg.template events<$queue_type>().current().empty()) {
                $direct
            } else {
                $decide_and_commit
            }
        };
    }
    const token_sequence fused_pass = emit_each(pgroup, fused_reads, fused_writes, ^^{ reg }, ^^{
        $mem_bind
        const ::std::uint32_t cur_raw = $state_var.current_state;
        if (cur_raw < ($n_tok)) [[likely]] {
            const AiStateId cur_st = static_cast<AiStateId>(cur_raw);
            match (cur_st) {
                ${fused_action_arms...; ^^{}}
            }
        }
    });
    token_sequence timer_pass;
    if (has_dedicated_timer)
        timer_pass = emit_each(pgroup, {}, {ai_state}, ^^{ reg }, ^^{
            (void)entity;
            if ($dedicated_timer) ++$state_var.state_ticks;
        });
    const token_sequence count_pass = emit_each(pgroup, {ai_state}, {}, ^^{ reg }, ^^{
        (void)entity;
        const ::std::uint32_t s = $state_var.current_state;
        if (s >= ($n_tok)) invalid = true;
        else ++counts[s];
        ++total;
    });
    const token_sequence place_pass = emit_each(pgroup, {ai_state}, {}, ^^{ reg }, ^^{
        const ::std::uint32_t s = $state_var.current_state;
        if (s < ($n_tok)) scratch.sorted[scratch.cursors[s]++] = entity;
    });

    const token_sequence task_refs = ^^{ ${task_refs_lb...} };
    const token_sequence state_table = emit_state_table("AiStateId", table, "action_count", "action_names");
    const token_sequence commit = emit_commit_transitions(world_type, ai_state, queue_type, fn_qual, {
        .state_enum = ^^{ AiStateId },
        .skip = ^^{ to_raw >= ($n_tok) },
        // An out-of-range current state commits as if from the fallback action.
        .from_state = ^^{ from_raw < ($n_tok) ? static_cast<AiStateId>(from_raw) : AiStateId::$fallback_ident },
        .before = ^^{
            match (from_st) {
                ${tag_migrate_remove...; ^^{}}
            }
        },
        .after = ^^{
            match (to_st) {
                ${tag_migrate_add...; ^^{}}
            }
        },
        .trace = ^^{
            if (trace) {
                const auto tmask = reg.template get<$trigger>(e);
                ::miyako::record_decision_trace(
                    trace, e, tick, from_raw, to_raw,
                    ::miyako::TransitionReason::condition, tmask ? tmask->bits : 0u, 0.0f);
            }
        },
    });

    return ^^{
        static_assert(::miyako::detail::valid_model<$world_type,$ai_state,$queue_type>());
        static_assert(::miyako::detail::is_soa<$world_type,$trigger>(),
                      "miyako: trigger masks require SoA storage");
        static_assert(requires($trigger t) {
            {t.bits} -> ::std::same_as<::std::uint32_t&>;
        }, "miyako: trigger masks require writable uint32 bits");
        $state_table
        inline constexpr ::std::size_t condition_count = ($nc_tok);

        struct TriggerBits {
            ${trig_consts...; ^^{}}
        };
        $phase1_fn

        ${ uses_lambda ? ^^{} : ^^{ [[gnu::always_inline]] inline } } AiStateId _miyako_match_next_state(
            AiStateId cur_st, ::std::uint32_t trig $mem_arg_decl) noexcept {
            $mem_unused
            return match (cur_st, trig) -> AiStateId {
                ${match_arms...; ^^{}}
            };
        }

        [[gnu::noinline]] $fn_qual void eval_transitions($world_type& reg) noexcept {
            auto& _miyako_events = reg.template events<$queue_type>();
            $trans_pass
        }

        $simd_decision_fn
        $fused_simd_decision_fn

        $commit

        template <::std::size_t MaxN>
        $fn_qual ::reisa::result<void> partition_by_state(
            $world_type& reg,
            ::miyako::StatePartitionScratch<($n_tok), MaxN>& scratch) noexcept {
            decltype(scratch.counts) counts{};
            ::std::size_t total = 0;
            bool invalid = false;
            $count_pass
            if (invalid) return ::std::unexpected(::reisa::error::invalid_argument);
            if (total > scratch.sorted.committed()) return ::std::unexpected(::reisa::error::capacity_exhausted);
            scratch.counts = counts;
            ::std::uint32_t run = 0u;
            for (::std::size_t s = 0u; s < ($n_tok); ++s) {
                scratch.offsets[s] = run;
                scratch.cursors[s] = run;
                run += scratch.counts[s];
            }
            scratch.offsets[($n_tok)] = run;
            $place_pass
            return {};
        }

        ${state_tasks...; ^^{}}

        // Stateless dedicated actions can run on disjoint columns. Advance their
        // common timer once after joining, matching the fused perception pass.
        using ActionSchedule = ::reisa::schedule<$world_type, $task_refs>;
        struct Schedule : ActionSchedule {
            template<::std::uint32_t J>
            static ::reisa::result<::reisa::apply_stats> run(
                $world_type& reg, ::hoshino::basic_executor<J>& ex, ::reisa::command_set<$world_type>& cmds) noexcept {
                auto result = ActionSchedule::run(reg, ex, cmds);
                if (!result) return result;
                $timer_pass
                return result;
            }
        };

        [[=::hoshino::hot]] $fn_qual ::reisa::result<void> step_fused(
            $world_type& reg,
            float dt,
            ::std::uint64_t tick = 0u,
            ::miyako::trace_ref trace = {}) noexcept {
            eval_conditions(reg);
            $decide_and_commit
            {
                auto& _miyako_events = reg.template events<$queue_type>();
                $fused_pass
            }
            ${dedicated_task_calls...; ^^{}}
            return commit_transitions(reg, tick, trace);
        }
    };
}

}

/// Synthesizes a zero-padding AiMemory struct via std::meta::define_aggregate containing
/// exact integer trackers for stateful nodes (MemorySequence, Repeat, Cooldown),
/// or a 0-byte empty tag struct when the BehaviorTree is purely reactive.
template <typename Tree>
consteval void define_ai_memory(std::meta::info incomplete_struct, bool pad_to_64_bytes = false) {
    using namespace std::meta;
    const auto plan = bt::detail::flatten_bt_plan(^^Tree);
    std::vector<info> members;
    members.reserve(plan.memory_trackers.size() + 16u);
    static_assert(sizeof(unsigned int) == 4u && std::is_unsigned_v<unsigned int>);
    const info u32_t = ^^unsigned int;
    for (std::size_t i = 0; i < plan.memory_trackers.size(); ++i) {
        data_member_options opts{};
        opts.name = plan.memory_trackers[i].field_name;
        if (pad_to_64_bytes && i == 0u) {
            opts.alignment = 64;
        }
        members.push_back(data_member_spec(u32_t, opts));
    }
    if (pad_to_64_bytes && !members.empty()) {
        const std::size_t used = members.size() * 4u;
        const std::size_t rem = (64u - (used % 64u)) % 64u;
        for (std::size_t p = 0; p < rem / 4u; ++p) {
            members.push_back(data_member_spec(u32_t, {
                .name = "_pad_" + std::to_string(p)
            }));
        }
    }
    define_aggregate(incomplete_struct, members);
}

/// Compile-time BehaviorTree reflection queries for static_assert & madi verification.
template <typename Tree>
consteval std::size_t bt_action_count() {
    return bt::detail::flatten_bt_plan(^^Tree).actions.size();
}

template <typename Tree>
consteval std::size_t bt_condition_count() {
    return bt::detail::flatten_bt_plan(^^Tree).conditions.size();
}

template <typename Tree>
consteval std::size_t bt_memory_tracker_count() {
    return bt::detail::flatten_bt_plan(^^Tree).memory_trackers.size();
}

template <typename Tree>
consteval bool bt_is_pure_reactive() {
    return bt::detail::flatten_bt_plan(^^Tree).memory_trackers.empty();
}

template <typename Tree>
consteval bool all_bt_states_reachable() {
    return bt::detail::bt_plan_all_reachable(bt::detail::flatten_bt_plan(^^Tree));
}

template <typename Tree, FixedString ActionName>
consteval std::uint32_t bt_state_id_of() {
    const auto plan = bt::detail::flatten_bt_plan(^^Tree);
    for (std::uint32_t i=0;i<plan.actions.size();++i)
        if (plan.actions[i].name==ActionName.view()) return i;
    throw "miyako::bt_state_id_of: Action name does not exist in BehaviorTree";
}

/// The trigger bits that must be set (`pos`) and clear (`neg`) for an action to be chosen.
struct bt_guard {
    std::uint32_t pos{}, neg{};
};
template <typename Tree, FixedString ActionName>
consteval bt_guard bt_guard_of() {
    const auto plan = bt::detail::flatten_bt_plan(^^Tree);
    for (const auto& a : plan.actions)
        if (a.name == ActionName.view()) return {a.pos_mask, a.neg_mask};
    throw "miyako::bt_guard_of: Action name does not exist in BehaviorTree";
}

template <typename Tree, FixedString CondName>
consteval std::uint32_t bt_trigger_bit_of() {
    const auto plan = bt::detail::flatten_bt_plan(^^Tree);
    for (const auto& c : plan.conditions) {
        if (c.name == CondName.view()) {
            return static_cast<std::uint32_t>(1u) << c.bit_index;
        }
    }
    throw "miyako::bt_trigger_bit_of: Condition name does not exist in BehaviorTree";
}


/// Language-macro form emitting the flattened behaviour tree into the current scope.
template <typename Tree,
          typename World,
          typename PerceptionGroup,
          typename Bindings = ActionBindings<>,
          typename QueueComp = AiTransitionEvent,
          typename MemoryComp = void>
__macro compile_bt() {
    return bt::detail::build_bt_tokens(
        ^^Tree, ^^World, ^^PerceptionGroup, ^^Bindings, ^^typename model_traits<QueueComp>::state, ^^typename model_traits<QueueComp>::triggers, ^^typename model_traits<QueueComp>::events, ^^MemoryComp);
}

}
