export module miyako_tests.planning;
import std;
import ibuki;
import miyako.flow_reference;
import reisa;
import miyako.ecs;
import madi.bench;
import madi;
export namespace miyako::tests {
[[=madi::Suite{"GOAP", "every world and goal matches independent Bellman-Ford shortest paths"}]] void
    policy_oracle();
[[=madi::Suite{"flow", "weighted distances, deterministic publication and SIMD parity"}]] void
    flow_parity();
}
module : private;
namespace miyako::tests::planning {
void miyako_oracle(unsigned nodes, unsigned start, unsigned edges, const unsigned *from, const unsigned *to,
                   const unsigned *weight, std::uint64_t *distance) {
    constexpr auto inf = std::numeric_limits<std::uint64_t>::max();
    for (unsigned i = 0; i < nodes; ++i)
        distance[i] = inf;
    distance[start] = 0;
    for (unsigned round = 1; round < nodes; ++round)
        for (unsigned e = 0; e < edges; ++e)
            if (distance[from[e]] != inf && distance[from[e]] + weight[e] < distance[to[e]])
                distance[to[e]] = distance[from[e]] + weight[e];
}

using namespace miyako;
enum class Phase { cold = 9, mid = -3, done = 40, alias = mid };
using F = GoapFacts<GoapFact<"key", bool>, GoapFact<"phase", Phase>>;
using K = Requires<"key", true>;
template <Phase P> using At = Requires<"phase", P>;
template <Phase P> using Set = Effects<"phase", P>;
using D =
    GoapDomain<F, GoapList<GoapStart<Requires<"key", false>, At<Phase::cold>>>,
               GoapList<GoapGoal<0, At<Phase::done>>, GoapGoal<1, Requires<"key", false>>,
                        GoapGoal<2, At<Phase::mid>, K>>,
               GoapList<GoapBinding<90, GoapAction<"take", 2, Effects<"key", true>>>,
                        GoapBinding<42, GoapAction<"first", 2, At<Phase::cold>, Set<Phase::mid>>>,
                        GoapBinding<1, GoapAction<"tie", 2, At<Phase::cold>, Set<Phase::mid>>>,
                        GoapBinding<13, GoapAction<"finish", 1, K, At<Phase::mid>, Set<Phase::done>>>,
                        GoapBinding<2, GoapAction<"direct", 9, At<Phase::cold>, Set<Phase::done>>>,
                        GoapBinding<3, GoapAction<"drop", 1, Effects<"key", false>>>,
                        GoapBinding<7, GoapAction<"reset", 4, Set<Phase::cold>>>>>;
using Stranded = GoapDomain<F, GoapList<GoapStart<Requires<"key", false>, At<Phase::cold>>>,
                            GoapList<GoapGoal<0, At<Phase::done>>>, GoapList<>>;
namespace stranded {
miyako::compile_goap<Stranded>!();
}
static_assert(stranded::solve_goap(0, 0).id == GoapDecision::NoPlan);
namespace compiled {
miyako::compile_goap<D>!();
}
static_assert(F::pack(true, Phase::alias) == 3 && !F::pack(false, static_cast<Phase>(22)));
static_assert(compiled::solve_goap(2, 0).id == 90 && compiled::solve_goap(0, 1).id == 42);
static_assert([] {
    for (auto result :
         {compiled::solve_goap(0, 4), compiled::solve_goap(0, 6), compiled::solve_goap(99, 2)}) {
        AiState value{41, 42, 43, 44};
        result.apply(value);
        if (value.current_state != 41 || value.next_state != 42 || value.state_ticks != 43 ||
            value.flags != 44)
            return false;
    }
    return true;
}());
template <std::size_t I> consteval auto bit_name() {
    FixedString s{"b00"};
    s.data[1] = char('0' + I / 10);
    s.data[2] = char('0' + I % 10);
    return s;
}
template <std::size_t... I>
auto boundary(std::index_sequence<I...>) -> GoapDomain<
    GoapFacts<GoapFact<bit_name<I>(), bool>...>, GoapList<GoapStart<Requires<bit_name<I>(), false>...>>,
    GoapList<GoapGoal<0, Requires<bit_name<sizeof...(I) - 1>(), true>>>,
    GoapList<GoapBinding<17, GoapAction<"set", 1, Effects<bit_name<sizeof...(I) - 1>(), true>>>>>;
template <std::size_t N> using Wide = decltype(boundary(std::make_index_sequence<N>{}));
namespace w32 {
miyako::compile_goap<Wide<32>>!();
}
namespace w33 {
miyako::compile_goap<Wide<33>>!();
}
namespace w64 {
miyako::compile_goap<Wide<64>>!();
}
static_assert(sizeof(Wide<32>::facts::word) == 4 && sizeof(Wide<33>::facts::word) == 8);
static_assert(w32::solve_goap(0, 1u << 31).id == GoapDecision::GoalSatisfied);
static_assert(w33::solve_goap(0, 1ull << 32).id == GoapDecision::GoalSatisfied);
static_assert(w64::solve_goap(0, 0).id == 17 &&
              w64::solve_goap(0, 1ull << 63).id == GoapDecision::GoalSatisfied);
struct Input {
    std::uint32_t world{}, goal{};
};
struct [[=reisa::soa{}]] Pos {
    float x{}, y{};
};
struct [[=reisa::soa{}]] Vel {
    float x{}, y{};
};
using Group = miyako::group<Input, AiState, Pos, Vel>;
using World = reisa::world<reisa::schema<reisa::capacity<32>, Input, AiState, Pos, Vel>>;
using Grid = ibuki::FlowFieldGrid<5, 4>;
// GOAP selection is a reisa system (reads Input, writes AiState); a system that reads AiState must
// run in a later wave.
inline void observe(reisa::query<World, reisa::read<AiState>> q) { q.each([](const AiState &) {}); }
using Select = reisa::schedule<World, ^^compiled::select_goap_states<World, &Input::world, &Input::goal>>;
static_assert(Select::wave_count == 1);
using Ordered = reisa::schedule<World, ^^compiled::select_goap_states<World, &Input::world, &Input::goal>, ^^observe>;
static_assert(Ordered::wave_count == 2);

struct Arc {
    unsigned from, to, cost, id;
};
struct Tactics { unsigned current_state,next_state,state_ticks; };
using TacticModel=model_components<Tactics,TriggerMask,AiTransitionEvent>;
using Tactical=reisa::world<reisa::schema<reisa::capacity<8>,Input,Tactics>>;
void check_policy() {
    auto custom=std::move(*Tactical::open({}));
    auto agent=custom.spawn(Input{0,0},Tactics{51,52,53});
    madi::REQUIRE!(agent.has_value());
    compiled::select_goap_states<Tactical,&Input::world,&Input::goal,TacticModel>(
        custom.query<reisa::read<Input>,reisa::write<Tactics>>());
    madi::EXPECT!(custom.get<Tactics>(*agent)->current_state==compiled::solve_goap(0,0).id);
    std::vector<Arc> arcs;
    for (unsigned w = 0; w < 6; ++w) {
        auto arc = [&](unsigned next, unsigned cost, unsigned id) {
            if (next != w)
                arcs.push_back({w, next, cost, id});
        };
        arc(w | 1, 2, 90);
        if (w / 2 == 0) {
            arc(w + 2, 2, 42);
            arc(w + 2, 2, 1);
        }
        if (w == 3)
            arc(5, 1, 13);
        if (w / 2 == 0)
            arc(w + 4, 9, 2);
        arc(w & ~1u, 1, 3);
        arc(w % 2, 4, 7);
    }
    std::vector<unsigned> from, to, weight;
    for (auto e : arcs) {
        from.push_back(e.from);
        to.push_back(e.to);
        weight.push_back(e.cost);
    }
    std::uint64_t distances[6][6]{};
    for (unsigned w = 0; w < 6; ++w)
        miyako_oracle(6, w, static_cast<unsigned>(from.size()), from.data(), to.data(), weight.data(),
                      distances[w]);
    for (unsigned goal = 0; goal < 3; ++goal) {
        auto done = [&](unsigned w) { return goal == 0 ? w / 2 == 2 : goal == 1 ? w % 2 == 0 : w == 3; };
        auto remaining = [&](unsigned w) {
            auto d = std::numeric_limits<std::uint64_t>::max();
            for (unsigned j = 0; j < 6; ++j)
                if (done(j))
                    d = std::min(d, distances[w][j]);
            return d;
        };
        for (unsigned w = 0; w < 6; ++w) {
            unsigned want = done(w) ? GoapDecision::GoalSatisfied : GoapDecision::NoPlan;
            if (!done(w))
                for (auto e : arcs)
                    if (e.from == w && e.cost + remaining(e.to) == remaining(w)) {
                        want = e.id;
                        break;
                    }
            madi::EXPECT!(compiled::solve_goap(goal,w).id==want);
        }
    }
    auto world = std::move(*World::open({}));
    std::vector<reisa::entity> ents;
    for (unsigned w = 0; w < 8; ++w)
        ents.push_back(*world.spawn(Input{w, 0}, AiState{51, 52, 53, 54}, Pos{}, Vel{}));
    compiled::select_goap_states_traced<World, &Input::world, &Input::goal>(
        world.query<reisa::read<Input>, reisa::write<AiState>>(), 7u, {});
    for (unsigned w = 0; w < 8; ++w) {
        const auto v = compiled::solve_goap(0, w).id;
        const auto st = *world.get<AiState>(ents[w]);
        madi::EXPECT!(st.current_state == (v < GoapDecision::GoalSatisfied ? v : 51u));
        madi::EXPECT!(st.state_ticks == (v < GoapDecision::GoalSatisfied && v != 51u ? 0u : 53u));
        madi::EXPECT!(st.next_state == (v < GoapDecision::GoalSatisfied ? v : 52u));
    }
}
}
namespace miyako::tests {
void policy_oracle() { planning::check_policy(); }
}
namespace miyako::tests {
void flow_parity() {
    using planning::Grid;
    Grid grid;
    Grid::Scratch scratch;
    Grid::Snapshot a{}, b{};
    const auto *active = static_cast<const Grid::Snapshot *>(nullptr);
    constexpr auto inf = std::numeric_limits<std::uint64_t>::max();
    constexpr std::array<int, 8> dx{0, 1, 0, -1, 1, 1, -1, -1}, dy{-1, 0, 1, 0, -1, 1, 1, -1};
    for (auto mode : {ibuki::FlowTopology::four_way_uniform, ibuki::FlowTopology::four_way_weighted,
                      ibuki::FlowTopology::eight_way_weighted}) {
        grid.terrain.fill(1);
        grid.terrain[1] = grid.terrain[5] = Grid::blocked;
        if (mode != ibuki::FlowTopology::four_way_uniform) {
            grid.terrain[8] = 9;
            grid.terrain[12] = 7;
        }
        auto ok = grid.rebuild({4, 3}, mode, 3, scratch, a);
        madi::EXPECT!(ok.has_value());
        std::vector<unsigned> from, to, cost;
        std::array<std::array<int, 8>, 20> next{};
        for (auto &row : next)
            row.fill(-1);
        for (int u = 0; u < 20; ++u) {
            if (grid.terrain[u] == Grid::blocked)
                continue;
            for (int d = 0; d < (mode == ibuki::FlowTopology::eight_way_weighted ? 8 : 4); ++d) {
                int x = u % 5 + dx[d], y = u / 5 + dy[d];
                if (x < 0 || x >= 5 || y < 0 || y >= 4)
                    continue;
                int v = 5 * y + x;
                if (grid.terrain[v] == Grid::blocked)
                    continue;
                if (d >= 4 && (grid.terrain[5 * (u / 5) + x] == Grid::blocked ||
                               grid.terrain[5 * y + u % 5] == Grid::blocked))
                    continue;
                next[u][d] = v;
                from.push_back(u);
                to.push_back(v);
                cost.push_back((d < 4 ? 1000u : 1414u) * grid.terrain[v]);
            }
        }
        std::array<std::uint64_t, 20> distances;
        for (unsigned u = 0; u < 20; ++u) {
            std::uint64_t row[20];
            planning::miyako_oracle(20, u, static_cast<unsigned>(cost.size()), from.data(), to.data(), cost.data(),
                          row);
            distances[u] = row[19];
        }
        for (unsigned u = 0; u < 20; ++u) {
            madi::EXPECT!(scratch.distance[u]==distances[u]);
            unsigned p = 0;
            for (int d = 0; d < 8; ++d) {
                auto v = next[u][d];
                if (v < 0 || distances[v] == inf ||
                    distances[u] != distances[v] + (d < 4 ? 1000u : 1414u) * grid.terrain[v])
                    continue;
                int scale = d < 4 ? 32767 : 23170;
                p = std::uint16_t(scale * dx[d]) | (unsigned(std::uint16_t(scale * dy[d])) << 16);
                break;
            }
            madi::EXPECT!(a.directions[u]==p);
        }
    }
    madi::EXPECT!(Grid::publish(active,a,3));
    auto old = a.directions;
    madi::EXPECT!(!grid.rebuild({1,0},ibuki::FlowTopology::eight_way_weighted,4,scratch,b));
    madi::EXPECT!(!Grid::publish(active,b,4));
    madi::EXPECT!(active==&a && a.directions==old);
    grid.terrain[2] = 0;
    madi::EXPECT!(!grid.rebuild({4,3},ibuki::FlowTopology::four_way_weighted,4,scratch,b));
    grid.terrain[2] = 1;
    // Build at different times, expose the exact same version on tick 3.
    auto replay = [&](int ready_tick) {
        std::array<float, 5> result{};
        const auto *visible = &std::as_const(a);
        for (int tick = 0; tick < 5; ++tick) {
            if (tick == ready_tick)
                (void)grid.rebuild({2, 1}, ibuki::FlowTopology::eight_way_weighted, 4, scratch, b);
            if (tick == 3)
                (void)Grid::publish(visible, b, 4);
            float x = 3.0f, y = 2.0f, vx{}, vy{};
            madi::EXPECT!((Grid::sample(*visible, 1, 2, {&x, 1}, {&y, 1}, {&vx, 1}, {&vy, 1})).has_value());
            result[tick] = vx + 2 * vy;
        }
        return result;
    };
    madi::EXPECT!(replay(0)==replay(3));
    constexpr std::size_t n = 65536;
    std::vector<float> x(n + 20), y(n + 20), sx(n + 20), sy(n + 20), vx(n + 20), vy(n + 20);
    for (std::size_t i = 0; i < x.size(); ++i) {
        x[i] = float(i % 5) * 1.25f;
        y[i] = float(i % 4) * 1.25f;
    }
    x[2] = -0.25f;
    x[3] = std::numeric_limits<float>::infinity();
    y[4] = std::numeric_limits<float>::quiet_NaN();
    x[5] = 0x1p31f;
    x[6] = 6.25f;
    y[7] = -0.125f;
    for (unsigned tail = 0; tail < 16; ++tail) {
        auto count = n + tail;
        for (auto *v : {&sx, &sy, &vx, &vy})
            std::fill(v->begin(), v->end(), 93.0f);
        auto span = [&](auto &v) { return std::span(v).subspan(1, count); };
        const auto measured = madi::bench::count([&] {
            flow_reference::sample_scalar(a.directions.data(), 5, 4, ibuki::flow_detail::scale(1.25f,7.3f),
                                          span(x).data(),span(y).data(),span(sx).data(),span(sy).data(),count);
            madi::EXPECT!((Grid::sample(a, 1.25f, 7.3f, span(x), span(y), span(vx), span(vy))).has_value());
        });
        madi::REQUIRE!(measured.has_value());
        madi::EXPECT!(measured->allocations == 0u);
        madi::EXPECT!(std::memcmp(sx.data(),vx.data(),sx.size()*sizeof(float))==0);
        madi::EXPECT!(std::memcmp(sy.data(),vy.data(),sy.size()*sizeof(float))==0);
        madi::EXPECT!(vx[0]==93.0f && vx[count+1]==93.0f && vy[count+1]==93.0f);
        for (int i = 2; i <= 7; ++i) {
            madi::EXPECT!(vx[i]==0 && vy[i]==0);
        }
    }
    auto world = std::move(*planning::World::open({}));
    const auto ent = *world.spawn(planning::Input{}, AiState{}, planning::Pos{3, 2}, planning::Vel{});
    madi::EXPECT!((steer_flow<Grid, planning::Group, &planning::Pos::x, &planning::Pos::y, &planning::Vel::x,
               &planning::Vel::y>(world, a, 1, 1)).has_value());
    madi::EXPECT!(world.get<planning::Vel>(ent)->x > 0);
}
}
