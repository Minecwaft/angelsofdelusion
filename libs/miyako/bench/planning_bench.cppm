export module miyako_bench.planning;
import std;
import ibuki;
import miyako.flow_reference;
import reisa;
import miyako.ecs;
import madi.bench;

export namespace miyako::bench_planning {
[[=madi::bench::Benchmark{"goap", "generated_64k"}]] void generated();
[[=madi::bench::Benchmark{"goap", "handwritten_64k"}]] void handwritten();
[[=madi::bench::Benchmark{"goap", "map_lookup_64k"}]] void lookup();
[[=madi::bench::Benchmark{"goap", "runtime_search_64k"}]] void runtime();
[[=madi::bench::Benchmark{"flow", "scalar_clustered_64k"}]] void scalar_clustered();
[[=madi::bench::Benchmark{"flow", "simd_clustered_64k"}]] void simd_clustered();
[[=madi::bench::Benchmark{"flow", "scalar_scattered_64k"}]] void scalar_scattered();
[[=madi::bench::Benchmark{"flow", "simd_scattered_64k"}]] void simd_scattered();
[[=madi::bench::Benchmark{"flow", "weighted_rebuild_256x256"}]] void rebuild();
}

module : private;
namespace miyako::bench_planning {
using Facts = GoapFacts<GoapFact<"charged", bool>, GoapFact<"armed", bool>, GoapFact<"done", bool>>;
template <unsigned M>
using Start = GoapStart<Requires<"charged", bool(M & 1)>, Requires<"armed", bool(M & 2)>,
                        Requires<"done", bool(M & 4)>>;
using Domain = GoapDomain<
    Facts, GoapList<Start<0>, Start<1>, Start<2>, Start<3>, Start<4>, Start<5>, Start<6>, Start<7>>,
    GoapList<GoapGoal<0, Requires<"done", true>>>,
    GoapList<GoapBinding<1, GoapAction<"charge", 2, Effects<"charged", true>>>,
             GoapBinding<2, GoapAction<"arm", 1, Requires<"charged", true>, Effects<"armed", true>>>,
             GoapBinding<3, GoapAction<"finish", 1, Requires<"armed", true>, Effects<"done", true>>>,
             GoapBinding<4, GoapAction<"expedite", 6, Effects<"done", true>>>>>;
namespace policy {
miyako::compile_goap<Domain>!();
}
constexpr unsigned manual(unsigned w) {
    if (w >= 8)
        return GoapDecision::NoPlan;
    return w & 4 ? GoapDecision::GoalSatisfied : w & 2 ? 3 : w & 1 ? 2 : 1;
}
static_assert([] {
    for (unsigned i = 0; i < 8; ++i)
        if (policy::solve_goap(0, i).id != manual(i))
            return false;
    return true;
}());
constexpr unsigned count = 65536;
const auto &worlds() {
    static const auto inputs = [] {
        std::array<unsigned, count> r;
        unsigned rng = 1337;
        for (auto &v : r) {
            rng = rng * 1664525u + 1013904223u;
            v = rng >> 29;
        }
        return r;
    }();
    return inputs;
}
template <class Select> void batch(Select select) {
    const auto &inputs = worlds();
    std::uint64_t sum = 0;
    // Keep input data observable for each iteration of the harness.
    madi::bench::do_not_optimize!(inputs.data());
    for (unsigned w : inputs)
        sum += select(w);
    madi::bench::do_not_optimize!(sum);
}
unsigned search(unsigned start) {
    if (start >= 8)
        return GoapDecision::NoPlan;
    if (start & 4)
        return GoapDecision::GoalSatisfied;
    using Work = std::tuple<unsigned, unsigned, unsigned>; // cost, first action, world
    std::priority_queue<Work, std::vector<Work>, std::greater<>> open;
    std::unordered_map<unsigned, std::pair<unsigned, unsigned>> best;
    open.emplace(0, 0, start);
    while (!open.empty()) {
        const auto [dist, first, w] = open.top();
        open.pop();
        if (w & 4)
            return first;
        auto relax = [&](unsigned n, unsigned cost, unsigned a) {
            if (n == w)
                return;
            auto label = std::pair{dist + cost, first ? first : a};
            auto [it, added] = best.try_emplace(n, label);
            if (!added && it->second <= label)
                return;
            it->second = label;
            open.emplace(label.first, label.second, n);
        };
        relax(w | 1, 2, 1);
        if (w & 1)
            relax(w | 2, 1, 2);
        if (w & 2)
            relax(w | 4, 1, 3);
        relax(w | 4, 6, 4);
    }
    return GoapDecision::NoPlan;
}
void generated() {
    batch([](unsigned w) { return policy::solve_goap(0, w).id; });
}
void handwritten() { batch(manual); }
void lookup() {
    static const auto table = [] {
        std::unordered_map<unsigned, unsigned> t;
        for (unsigned i = 0; i < 8; ++i)
            t.emplace(i, manual(i));
        return t;
    }();
    batch([](unsigned w) {
        const auto found = table.find(w);
        return found == table.end() ? GoapDecision::NoPlan : found->second;
    });
}
void runtime() {
    static const bool checked = [] {
        for (unsigned w = 0; w < 8; ++w)
            if (search(w) != manual(w))
                std::terminate();
        return true;
    }();
    (void)checked;
    batch(search);
}

using Grid = ibuki::FlowFieldGrid<256, 256>;
// soa: steer_flow gathers positions and velocities as whole columns.
struct [[=reisa::soa{}]] Pos {
    float x, y;
};
struct [[=reisa::soa{}]] Vel {
    float x, y;
};
using Group = miyako::group<Pos, Vel>;
using World = reisa::world<reisa::schema<reisa::capacity<count>, Pos, Vel>>;
struct Workload {
    Grid grid;
    Grid::Scratch scratch;
    Grid::Snapshot field;
    World world = std::move(*World::open({}));
    explicit Workload(bool mixed) {
        for (unsigned i = 0; i < Grid::cell_count; ++i)
            grid.terrain[i] = 1u + std::uint16_t((i / 128) % 3);
        if (!grid.rebuild({127, 130}, ibuki::FlowTopology::eight_way_weighted, 0, scratch, field))
            std::terminate();
        unsigned rng = 33;
        std::vector<float> x(count), y(count);
        for (unsigned i = 0; i < count; ++i) {
            rng = rng * 1664525u + 1013904223u;
            auto pos = mixed ? rng >> 16 : ((i / 256) % 16) * 256 + i % 16;
            x[i] = float(pos % 256);
            y[i] = float(pos / 256);
            (void)world.spawn(Pos{x[i], y[i]}, Vel{});
        }
        // Check the sampler on these exact positions and field before madi.bench starts sampling:
        // the AVX-512 path at every misalignment against the scalar one.
        std::vector<float> ref_x(count), ref_y(count), vx(count), vy(count);
        flow_reference::sample_scalar(field.directions.data(), 256, 256, ibuki::flow_detail::scale(1,5),
                                      x.data(), y.data(), ref_x.data(), ref_y.data(), count);
        const std::span<const float> sx(x), sy(y);
        for (std::size_t offset = 0; offset < 16; ++offset) {
            std::ranges::fill(vx, -19.0f);
            std::ranges::fill(vy, -19.0f);
            if (!Grid::sample(field, 1, 5, sx.subspan(offset), sy.subspan(offset), std::span(vx).subspan(offset),
                         std::span(vy).subspan(offset))) std::terminate();
            const auto bytes = (count - offset) * sizeof(float);
            if (std::memcmp(vx.data() + offset, ref_x.data() + offset, bytes)
                || std::memcmp(vy.data() + offset, ref_y.data() + offset, bytes)
                || (offset && (vx[offset - 1] != -19.0f || vy[offset - 1] != -19.0f)))
                std::terminate();
        }
    }
};
template <bool Mixed> Workload &workload() {
    static auto w = std::make_unique<Workload>(Mixed);
    return *w;
}
template <bool Mixed, bool Simd> void steer() {
    auto &w = workload<Mixed>();
    if constexpr (Simd)
        { if (!steer_flow<Grid, Group, &Pos::x, &Pos::y, &Vel::x, &Vel::y>(w.world, w.field, 1, 5)) std::terminate(); }
    else
        w.world.template query<reisa::read<Pos>, reisa::write<Vel>>().each_chunk([&](auto p, auto v, std::size_t n) {
            flow_reference::sample_scalar(w.field.directions.data(), 256, 256, ibuki::flow_detail::scale(1,5),
                                          p.x.p, p.y.p, v.x.p, v.y.p, n);
        });
    double checksum = 0.0;
    w.world.template query<reisa::read<Vel>>().each([&](reisa::entity, const Vel &v) {
        checksum += static_cast<double>(v.x) + static_cast<double>(v.y);
    });
    madi::bench::do_not_optimize!(checksum);
}
void scalar_clustered() { steer<false, false>(); }
void simd_clustered() { steer<false, true>(); }
void scalar_scattered() { steer<true, false>(); }
void simd_scattered() { steer<true, true>(); }
void rebuild() {
    auto &w = workload<false>();
    const auto r = w.grid.rebuild({127, 130}, ibuki::FlowTopology::eight_way_weighted, w.field.generation + 1,
                                  w.scratch, w.field);
    madi::bench::do_not_optimize!(r.has_value());
    madi::bench::do_not_optimize!(w.field.directions.data());
}
}
