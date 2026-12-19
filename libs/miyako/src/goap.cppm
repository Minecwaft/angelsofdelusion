export module miyako.ecs:goap;
export import reisa;
export import :core;
import :trace;

export namespace miyako {

template <class... T> struct GoapList {};
template <FixedString Name, auto Value> struct Requires {
    static constexpr auto name = Name;
    static constexpr auto value = Value;
};
template <FixedString Name, auto Value> struct Effects : Requires<Name, Value> {};
template <class... Terms> struct GoapStart {
    using terms = GoapList<Terms...>;
};
template <std::uint32_t Id, class... Terms> struct GoapGoal : GoapStart<Terms...> {
    static constexpr auto id = Id;
};
template <FixedString Name, std::uint32_t Cost = 1, class... Terms> struct GoapAction {
    static constexpr auto name = Name;
    static constexpr auto cost = Cost;
    using terms = GoapList<Terms...>;
};
template <auto State, class Action> struct GoapBinding {
    static_assert(std::is_integral_v<decltype(State)> || std::is_enum_v<decltype(State)>);
    static_assert(static_cast<std::uint64_t>(State) < std::numeric_limits<std::uint32_t>::max() - 1u,
                  "GOAP action ID out of range");
    static constexpr auto id = static_cast<std::uint32_t>(State);
    using action = Action;
};
struct GoapLimits {
    std::size_t worlds{4096}, edges{65536}, policies{65536};
};

struct GoapDecision {
    static constexpr std::uint32_t NoPlan = std::numeric_limits<std::uint32_t>::max();
    static constexpr std::uint32_t GoalSatisfied = std::numeric_limits<std::uint32_t>::max() - 1;
    std::uint32_t id{NoPlan};
    template<class State> constexpr void apply(State &state) const noexcept {
        if (id >= GoalSatisfied) return;
        state.next_state = id;
        if (state.current_state != id) {
            state.current_state = id;
            state.state_ticks = 0;
        }
    }
    template<class State> void apply(State &state, reisa::entity e, std::uint64_t tick, trace_ref trace) const noexcept {
        const auto from = state.current_state;
        apply(state);
        if (trace && from != state.current_state)
            record_decision_trace(trace, e, tick, from, id, TransitionReason::goap);
    }
};

template <FixedString Name, class T> struct GoapFact {
    static_assert(std::same_as<T, bool> || std::is_enum_v<T>, "GOAP fact requires bool or enum");
    static constexpr auto name = Name;
    using type = T;
    static constexpr auto values = [] consteval {
        if constexpr (std::same_as<T, bool>)
            return std::array{false, true};
        else {
            constexpr auto n = std::meta::enumerators_of(^^T).size();
            static_assert(n > 0, "GOAP enum requires enumerators");
            std::array<T, n> result{};
            std::size_t count = 0;
            for (auto e : std::meta::enumerators_of(^^T)) {
                const T value = std::meta::extract<T>(std::meta::constant_of(e));
                if (std::find(result.begin(), result.begin() + count, value) == result.begin() + count)
                    result[count++] = value;
            }
            for (auto i = count; i < n; ++i)
                result[i] = result[count - 1];
            return result;
        }
    }();
    static constexpr unsigned width = [] {
        auto n = values.size();
        while (n > 1 && values[n - 1] == values[n - 2])
            --n;
        return static_cast<unsigned>(std::bit_width(n - 1));
    }();
    static constexpr std::optional<std::uint64_t> ordinal(T value) noexcept {
        auto it = std::find(values.begin(), values.end(), value);
        if (it == values.end())
            return {};
        return static_cast<std::uint64_t>(it - values.begin());
    }
};

namespace goap::detail {
struct Test {
    std::uint64_t mask{}, bits{};
};
template <class Term> inline constexpr bool effect = false;
template <FixedString Name, auto V> inline constexpr bool effect<Effects<Name, V>> = true;
template <class> inline constexpr bool requirement = false;
template <FixedString Name, auto V> inline constexpr bool requirement<Requires<Name, V>> = true;
template <class... T, class F> constexpr void each(GoapList<T...>, [[maybe_unused]] F fn) {
    (fn.template operator()<T>(), ...);
}
// The query of select_goap_states: read the world and goal fields' components, write AiState.
template <class World, auto WorldField, auto GoalField,class Model=AiTransitionEvent> struct SelectQuery {
    using State=typename model_traits<Model>::state;
    using WO = typename ::hoshino::reflection::member_ptr_traits<decltype(WorldField)>::owner;
    using GO = typename ::hoshino::reflection::member_ptr_traits<decltype(GoalField)>::owner;
    using type = std::conditional_t<
        std::same_as<WO, GO>,
        ::reisa::query<World, ::reisa::read<WO>, ::reisa::write<State>>,
        ::reisa::query<World, ::reisa::read<WO>, ::reisa::read<GO>, ::reisa::write<State>>>;
};
}

template <class... Facts> struct GoapFacts {
    static constexpr unsigned bits = (0u + ... + Facts::width);
    static_assert(bits <= 64, "GOAP schema exceeds 64 bits");
    using word = std::conditional_t<(bits <= 32), std::uint32_t, std::uint64_t>;
    static constexpr std::array<std::string_view, sizeof...(Facts)> names{Facts::name.view()...};
    static_assert(
        [] {
            for (std::size_t i = 0; i < names.size(); ++i)
                if (names[i].empty() ||
                    std::find(names.begin(), names.begin() + i, names[i]) != names.begin() + i)
                    return false;
            return true;
        }(),
        "GOAP fact names must be nonempty and unique");
    static constexpr std::optional<word> pack(typename Facts::type... values) noexcept {
        std::uint64_t out{};
        unsigned offset{};
        bool valid = true;
        auto append = [&]<class F>(typename F::type value) {
            const auto ordinal = F::ordinal(value);
            if (!ordinal)
                valid = false;
            else if constexpr (F::width != 0)
                out |= *ordinal << offset;
            offset += F::width;
        };
        (append.template operator()<Facts>(values), ...);
        if (!valid)
            return {};
        return static_cast<word>(out);
    }
    template <class Term> static constexpr auto term() {
        using namespace goap::detail;
        Test test;
        std::size_t index = 0, selected = names.size();
        unsigned offset = 0;
        auto visit = [&]<class F> {
            if constexpr (F::name.view() == Term::name.view()) {
                static_assert(std::same_as<typename F::type, std::remove_cv_t<decltype(Term::value)>>,
                              "GOAP fact value has wrong type");
                constexpr auto value = F::ordinal(Term::value);
                static_assert(value.has_value(), "GOAP invalid enum fact value");
                if constexpr (F::width != 0) {
                    test.mask = ((std::uint64_t{1} << F::width) - 1) << offset;
                    test.bits = *value << offset;
                }
                selected = index;
            }
            offset += F::width;
            ++index;
        };
        (visit.template operator()<Facts>(), ...);
        if (selected == names.size())
            throw "GOAP unknown fact";
        return std::pair{selected, test};
    }
};

template <class Facts, class Starts, class Goals, class Actions, GoapLimits Limits = {}>
struct GoapDomain {
    using facts = Facts;
    using starts = Starts;
    using goals = Goals;
    using actions = Actions;
    static constexpr auto limits = Limits;
};

namespace goap::detail {
template <class Facts, bool WantEffects, class Terms>
constexpr Test collect(Terms terms, bool complete = false) {
    Test result;
    std::array<bool, Facts::names.size()> seen{};
    each(terms, [&]<class T> {
        static_assert(requirement<T> || effect<T>, "GOAP invalid fact term");
        if constexpr (effect<T> == WantEffects) {
            constexpr auto part = Facts::template term<T>();
            if (seen[part.first])
                throw "GOAP duplicate or contradictory assignment";
            seen[part.first] = true;
            result.mask |= part.second.mask;
            result.bits |= part.second.bits;
        }
    });
    if (complete && std::find(seen.begin(), seen.end(), false) != seen.end())
        throw "GOAP incomplete starting world";
    return result;
}
template <class Facts, class S> constexpr Test observation() {
    each(typename S::terms{},
         []<class T> { static_assert(requirement<T>, "GOAP starts and goals require fact values"); });
    return collect<Facts, false>(typename S::terms{}, !requires { S::id; });
}
struct Action {
    Test need, set;
    std::uint32_t id, cost;
    std::string_view name;
};
struct Goal {
    Test need;
    std::uint32_t id;
};
struct Incoming {
    std::size_t world, action;
};
struct Policy {
    std::vector<std::uint64_t> worlds;
    std::vector<Goal> goals;
    std::vector<std::uint32_t> decisions; // goal-major
};

// The index only exists during constant evaluation. Store integer indices so
// growing the world and incoming-edge vectors cannot invalidate a key.
struct WorldIndex {
    std::vector<std::size_t> slots = std::vector<std::size_t>(16, 0);
    constexpr std::size_t slot(std::uint64_t key, const std::vector<std::uint64_t> &worlds) const {
        auto i = hoshino::splitmix64_mix(key) & (slots.size() - 1);
        while (slots[i] && worlds[slots[i] - 1] != key)
            i = (i + 1) & (slots.size() - 1);
        return i;
    }
    constexpr void grow(const std::vector<std::uint64_t> &worlds) {
        slots.assign(slots.size() * 2, 0);
        for (std::size_t i = 0; i < worlds.size(); ++i)
            slots[slot(worlds[i], worlds)] = i + 1;
    }
};

template <class D> consteval Policy solve() {
    using Facts = typename D::facts;
    std::vector<Action> actions;
    each(typename D::actions{}, [&]<class B> {
        using A = typename B::action;
        static_assert(A::cost > 0, "GOAP action cost must be positive");
        for (auto &prior : actions)
            if (prior.id == B::id || prior.name == A::name.view())
                throw "GOAP duplicate action binding";
        actions.push_back({collect<Facts, false>(typename A::terms{}),
                           collect<Facts, true>(typename A::terms{}), B::id, A::cost, A::name.view()});
    });
    Policy p;
    each(typename D::goals{}, [&]<class G> {
        for (auto &prior : p.goals)
            if (prior.id == G::id)
                throw "GOAP duplicate goal ID";
        p.goals.push_back({observation<Facts, G>(), G::id});
    });
    if (p.goals.empty())
        throw "GOAP requires goals";
    std::vector<std::vector<Incoming>> incoming;
    WorldIndex index;
    auto add = [&](std::uint64_t w) {
        if (p.worlds.size() >= index.slots.size() / 2)
            index.grow(p.worlds);
        const auto bucket = index.slot(w, p.worlds);
        if (index.slots[bucket])
            return index.slots[bucket] - 1;
        auto n = p.worlds.size();
        if (n >= D::limits.worlds)
            throw "GOAP reachable-world budget exceeded";
        if (n >= D::limits.policies / p.goals.size())
            throw "GOAP world/goal budget exceeded";
        p.worlds.push_back(w);
        incoming.emplace_back();
        index.slots[bucket] = n + 1;
        return n;
    };
    each(typename D::starts{}, [&]<class S> { add(observation<Facts, S>().bits); });
    if (p.worlds.empty())
        throw "GOAP requires starting worlds";
    std::size_t edges = 0;
    for (std::size_t i = 0; i < p.worlds.size(); ++i) {
        auto w = p.worlds[i];
        for (std::size_t a = 0; a < actions.size(); ++a) {
            auto &act = actions[a];
            if ((w & act.need.mask) != act.need.bits)
                continue;
            auto next = (w & ~act.set.mask) | act.set.bits;
            if (next == w)
                continue;
            if (edges++ >= D::limits.edges)
                throw "GOAP edge budget exceeded";
            auto dest = add(next);
            incoming[dest].push_back({i, a});
        }
    }
    using Node = std::pair<std::uint64_t, std::size_t>;
    for (auto goal : p.goals) {
        std::vector<Node> heap;
        std::vector<std::uint64_t> dist(p.worlds.size(), std::numeric_limits<std::uint64_t>::max());
        std::vector<std::size_t> best(p.worlds.size(), std::numeric_limits<std::size_t>::max());
        for (std::size_t w = 0; w < p.worlds.size(); ++w)
            if ((p.worlds[w] & goal.need.mask) == goal.need.bits) {
                dist[w] = 0;
                heap.emplace_back(0, w);
            }
        std::make_heap(heap.begin(), heap.end(), std::greater<>{});
        while (!heap.empty()) {
            std::pop_heap(heap.begin(), heap.end(), std::greater<>{});
            auto [cost, to] = heap.back();
            heap.pop_back();
            if (cost != dist[to])
                continue;
            for (auto [from, a] : incoming[to]) {
                if (cost >= std::numeric_limits<std::uint64_t>::max() - actions[a].cost)
                    throw "GOAP path cost overflow";
                auto alt = cost + actions[a].cost;
                if (alt == dist[from])
                    best[from] = std::min(best[from], a);
                if (alt >= dist[from])
                    continue;
                dist[from] = alt;
                best[from] = a;
                heap.emplace_back(alt, from);
                std::push_heap(heap.begin(), heap.end(), std::greater<>{});
            }
        }
        for (std::size_t i = 0; i < p.worlds.size(); ++i)
            p.decisions.push_back(dist[i] == 0 ? GoapDecision::GoalSatisfied
                                  : best[i] == std::numeric_limits<std::size_t>::max()
                                      ? GoapDecision::NoPlan
                                      : actions[best[i]].id);
    }
    return p;
}

template <class D> consteval std::meta::token_sequence generate() {
    using namespace std::meta;
    using Word = typename D::facts::word;
    const auto word = ^^Word;
    const auto policy = solve<D>();
    std::vector<token_sequence> goals;
    for (std::size_t g = 0; g < policy.goals.size(); ++g) {
        std::vector<token_sequence> cases;
        for (std::size_t i = 0; i < policy.worlds.size(); ++i) {
            auto id = policy.decisions[g * policy.worlds.size() + i];
            if (id == GoapDecision::NoPlan)
                continue;
            const auto w = reflect_constant(static_cast<Word>(policy.worlds[i]));
            const auto action = reflect_constant(id);
            cases.push_back(^^{ case ($w) => ::miyako::GoapDecision{ $action }; });
        }
        auto goal = reflect_constant(policy.goals[g].id);
        goals.push_back(^^{ case ($goal) => match (world) -> ::miyako::GoapDecision {
            ${cases...; ^^{}} case _ => ::miyako::GoapDecision{};
        }; });
    }
    return ^^{
        [[gnu::always_inline]] inline constexpr ::miyako::GoapDecision
        solve_goap(::std::uint32_t goal, $word world) noexcept {
            return match (goal) -> ::miyako::GoapDecision {
                ${goals...; ^^{}} case _ => ::miyako::GoapDecision{};
            };
        }
        template<class World,auto WorldField,auto GoalField,bool Trace = true,class Model=::miyako::AiTransitionEvent>
        inline void select_goap_states_traced(
            typename ::miyako::goap::detail::SelectQuery<World,WorldField,GoalField,Model>::type q,
            ::std::uint64_t tick, ::miyako::trace_ref trace) noexcept {
            static_assert(::std::same_as<typename ::hoshino::reflection::member_ptr_traits<decltype(WorldField)>::field,$word>);
            static_assert(::std::same_as<typename ::hoshino::reflection::member_ptr_traits<decltype(GoalField)>::field,::std::uint32_t>);
            using WO = typename ::hoshino::reflection::member_ptr_traits<decltype(WorldField)>::owner;
            using GO = typename ::hoshino::reflection::member_ptr_traits<decltype(GoalField)>::owner;
            auto pick = [&](::reisa::entity e, typename ::miyako::model_traits<Model>::state& st, $word world, ::std::uint32_t goal) noexcept {
                if constexpr (Trace) solve_goap(goal, world).apply(st, e, tick, trace);
                else solve_goap(goal, world).apply(st);
            };
            if constexpr (::std::same_as<WO, GO>) {
                q.each([&](::reisa::entity e, const WO& in, typename ::miyako::model_traits<Model>::state& st) { pick(e, st, in.*WorldField, in.*GoalField); });
            } else {
                q.each([&](::reisa::entity e, const WO& w, const GO& g, typename ::miyako::model_traits<Model>::state& st) { pick(e, st, w.*WorldField, g.*GoalField); });
            }
        }
        template<class World,auto WorldField,auto GoalField,class Model=::miyako::AiTransitionEvent>
        inline void select_goap_states(
            typename ::miyako::goap::detail::SelectQuery<World,WorldField,GoalField,Model>::type q) noexcept {
            select_goap_states_traced<World,WorldField,GoalField,false,Model>(q, 0u, {});
        }
    };
}
}

template <class Domain> __macro compile_goap() { return goap::detail::generate<Domain>(); }
}
