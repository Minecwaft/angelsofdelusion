export module miyako_bench.scaling;
import std;
import ibuki;
import reisa;
import miyako.ecs;
import madi.bench;

export namespace miyako::scaling {
template <unsigned Buckets, bool Crowd> struct points {
    static constexpr unsigned count = 16384;
    using grid_type = ibuki::SpatialHashGrid<reisa::entity, count, Buckets>;
    grid_type grid = std::move(*grid_type::open(4));
    points() {
        for (unsigned i = 0; i < count; ++i) {
            const float pitch = Crowd ? 0.01f : 8.f;
            if (!grid.insert(reisa::entity::make(i, 1), (int(i % 128) - 64) * pitch,
                             (int(i / 128) - 64) * pitch)) std::terminate();
        }
    }
    void query() const noexcept {
        unsigned hits = 0;
        for (unsigned i = 0; i < count; i += 64)
            if (!grid.query_radius(grid.points[i].x, grid.points[i].y, 4, [&](auto, float, float, float) { ++hits; })) std::terminate();
        if (hits != (Crowd ? count : 1) * 256) std::terminate();
        madi::bench::do_not_optimize!(hits);
    }
};
[[=madi::bench::Benchmark{"scale", "sparse_16k"}]] void sparse(points<16384, false> &p) { p.query(); }
[[=madi::bench::Benchmark{"scale", "collisions_16k"}]] void collisions(points<64, false> &p) { p.query(); }
[[=madi::bench::Benchmark{"scale", "crowd_16k"}]] void crowd(points<16384, true> &p) { p.query(); }

template <unsigned N> struct paths {
    std::unique_ptr<ibuki::GridPathfinder<N, N>> grid = std::make_unique<ibuki::GridPathfinder<N, N>>();
    std::array<ibuki::GridCoord, 16> path{};
    void run() noexcept {
        auto n = grid->find_path({7, 7}, {15, 11}, path);
        if (!n || *n != 13) std::terminate();
        madi::bench::do_not_optimize!(path.data());
    }
};
[[=madi::bench::Benchmark{"scale", "astar_256"}]] void short256(paths<256> &p) { p.run(); }
[[=madi::bench::Benchmark{"scale", "astar_1024"}]] void short1024(paths<1024> &p) { p.run(); }

using field = ibuki::FlowFieldGrid<256, 256>;
struct destinations {
    field grid;
    field::Scratch scratch;
    std::array<field::Snapshot, 8> fields{};
    destinations() {
        for (unsigned i = 0; i < grid.cell_count; ++i)
            grid.terrain[i] = 1 + (i / 128) % 3;
    }
};
[[=madi::bench::Benchmark{"scale", "rebuild"}, =madi::bench::cases{std::array{
    std::tuple{1u}, std::tuple{4u}, std::tuple{8u}}}]]
void rebuild(unsigned count) {
    static auto d = std::make_unique<destinations>();
    for (unsigned i = 0; i < count; ++i) {
        auto &out = d->fields[i];
        const ibuki::GridCoord goal{127 + int(i * 13), 130 - int(i * 9)};
        if (!d->grid.rebuild(goal, ibuki::FlowTopology::eight_way_weighted, out.generation + 1, d->scratch, out))
            std::terminate();
        madi::bench::do_not_optimize!(out.directions.data());
    }
}

struct Agent { unsigned active, value; };
using Agents = reisa::world<reisa::schema<Agent, AiState, AiTransitionEvent4K>>;
inline bool active(const Agent &a) noexcept { return a.active != 0; }
inline void think(Agent &a) noexcept { a.value = a.value * 1664525u + 1013904223u; }
using Brain = StateMachine<
    State<"Seek", Do<think>, Transition<"Follow", active>>,
    State<"Follow", Do<think>, Transition<"Seek", active>>>;
namespace ai {
    miyako::compile_fsm<Brain, Agents, group<AiState, Agent>, AiTransitionEvent4K>!();
}
inline Agents populate(unsigned count, unsigned percent) {
    auto w = std::move(*Agents::open({.capacity = count, .max_tables = 4}));
    for (unsigned i = 0; i < count; ++i)
        if (!w.spawn(Agent{unsigned(i < count * percent / 100), i}, AiState{})) std::terminate();
    return w;
}
template <unsigned Count, unsigned Percent> struct burst {
    Agents w = populate(Count, Percent);
    void run() noexcept {
        if (!ai::step_fused(w, 1.f / 60)) std::terminate();
        madi::bench::do_not_optimize!(w.get<AiState>(w.at(0))->current_state);
    }
};
[[=madi::bench::Benchmark{"scale", "burst_4096_1pct"}]]
void burst_4096_1(burst<4096, 1> &f) noexcept { f.run(); }
[[=madi::bench::Benchmark{"scale", "burst_4096_25pct"}]]
void burst_4096_25(burst<4096, 25> &f) noexcept { f.run(); }
[[=madi::bench::Benchmark{"scale", "burst_4096_100pct"}]]
void burst_4096_100(burst<4096, 100> &f) noexcept { f.run(); }
[[=madi::bench::Benchmark{"scale", "burst_65536_1pct"}]]
void burst_65536_1(burst<65536, 1> &f) noexcept { f.run(); }
[[=madi::bench::Benchmark{"scale", "burst_65536_25pct"}]]
void burst_65536_25(burst<65536, 25> &f) noexcept { f.run(); }
[[=madi::bench::Benchmark{"scale", "burst_65536_100pct"}]]
void burst_65536_100(burst<65536, 100> &f) noexcept { f.run(); }
[[=madi::bench::Benchmark{"scale", "burst_262144_1pct"}]]
void burst_262144_1(burst<262144, 1> &f) noexcept { f.run(); }
[[=madi::bench::Benchmark{"scale", "burst_262144_25pct"}]]
void burst_262144_25(burst<262144, 25> &f) noexcept { f.run(); }
[[=madi::bench::Benchmark{"scale", "burst_262144_100pct"}]]
void burst_262144_100(burst<262144, 100> &f) noexcept { f.run(); }

struct correction {
    Agents w = populate(4096, 25);
    std::vector<std::byte> saved = std::vector<std::byte>(reisa::state_size(w));
    correction() { if (!reisa::save_state(w, saved)) std::terminate(); }
    void run(unsigned depth) noexcept {
        if (!reisa::restore_state(w, saved)) std::terminate();
        for (unsigned t = 1; t <= depth; ++t) {
            if (!ai::step_fused(w, 1.f / 60, t)) std::terminate();
            for (unsigned i = 0; i < 64; ++i) {
                if (!w.destroy(w.at(i)) || !w.spawn(Agent{1, t + i}, AiState{})) std::terminate();
            }
            w.advance();
        }
        madi::bench::do_not_optimize!(reisa::world_hash(w));
    }
};
[[=madi::bench::Benchmark{"scale", "ai_replay"}, =madi::bench::cases{std::array{
    std::tuple{1u}, std::tuple{4u}, std::tuple{8u}, std::tuple{16u}}}]]
void replay(unsigned depth) {
    static correction c;
    c.run(depth);
}

inline int footprint() {
    std::println("A* workspace bytes, 256 and 1024 grids, {} and {}", sizeof(ibuki::GridPathfinder<256, 256>),
                 sizeof(ibuki::GridPathfinder<1024, 1024>));
    std::println("Flow grid {} B, shared scratch {} B, each destination {} B", sizeof(field),
                 sizeof(field::Scratch), sizeof(field::Snapshot));
    using Grid = points<16384, false>::grid_type;
    // One next-slot link and two stamped hash slots per point.
    constexpr auto slot_bytes = sizeof(Grid::point) + sizeof(reisa::entity) + 3 * sizeof(std::int32_t);
    std::println("Spatial records and indices {} B plus 4 B per bucket, 256 queries, sparse hits 256, crowd hits 4194304",
                 16384 * slot_bytes);
    correction c;
    std::println("Replay checkpoint {} B, 4096 agents, 64 replacements per tick", c.saved.size());
    for (unsigned count : {4096u, 65536u, 262144u}) {
        auto w = populate(count, 100);
        auto measured = madi::bench::count([&] {
            if (!ai::step_fused(w, 1.f / 60)) std::terminate();
        });
        if (!measured || measured->allocations) return 1;
        for (unsigned i = 0; i < count; ++i)
            if (w.get<AiState>(w.at(i))->current_state != 1) return 1;
        std::println("{} agents, table {} B, event buffers and pending targets {} B", count, w.stats().table_bytes,
                     (3 * 4096 + count) * sizeof(reisa::entity));
    }
    points<16384, false> spaced;
    points<64, false> collided;
    points<16384, true> dense;
    paths<256> small;
    paths<1024> large;
    rebuild(8);
    c.run(16);
    const auto reference = reisa::world_hash(c.w);
    auto measured = madi::bench::count([&] {
        spaced.query();
        collided.query();
        dense.query();
        small.run();
        large.run();
        rebuild(8);
        c.run(16);
    });
    if (!measured || !measured->allocations_tracked || measured->allocations || reisa::world_hash(c.w) != reference)
        return 1;
    std::println("Steady-state allocations in burst, spatial, path, field and replay audits, 0");
    return 0;
}
}
