export module reisa_bench.hierarchy;
import std;
import madi.bench;
import reisa;

export namespace reisa_bench {
inline constexpr std::uint32_t hierarchy_count = 65'536;

struct BBone {
    float local_x, world_x;
};
struct [[=reisa::relation{.max_depth = 16}]] child_of {};
using hierarchy_world = reisa::world<reisa::schema<BBone, child_of>>;

struct hierarchy_fixture {
    hierarchy_world w = std::move(*hierarchy_world::open({.capacity = hierarchy_count, .max_tables = 4}));
    std::vector<reisa::entity> es;
    explicit hierarchy_fixture(bool linked = true) {
        es.reserve(hierarchy_count);
        for (std::uint32_t i = 0; i < hierarchy_count; ++i)
            es.push_back(*w.spawn(BBone{1.0f, 0.0f}));
        if (linked)
            for (std::uint32_t i = 1; i < hierarchy_count; ++i)
                (void)w.attach<child_of>(es[i], es[(i - 1) >> 2]);
    }
};
struct hierarchy_build_fixture : hierarchy_fixture {
    hierarchy_build_fixture() : hierarchy_fixture(false) {}
};

[[=madi::bench::Benchmark{"hierarchy_64k", "reisa_cascade"}, =madi::bench::throughput{.items = hierarchy_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void hierarchy_cascade(hierarchy_fixture &f) noexcept {
    f.w.cascade<child_of, BBone>([](BBone &b, const BBone *p) noexcept { b.world_x = (p ? p->world_x : 0.0f) + b.local_x; });
    madi::bench::do_not_optimize!(f.es.back().bits);
}

[[=madi::bench::Benchmark{"hierarchy_build_64k", "reisa"}, =madi::bench::throughput{.items = hierarchy_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void hierarchy_build(hierarchy_build_fixture &f) noexcept {
    std::uint32_t ok = 0;
    for (std::uint32_t i = 1; i < hierarchy_count; ++i)
        ok += f.w.attach<child_of>(f.es[i], f.es[(i - 1) >> 2]).has_value();
    for (std::uint32_t i = hierarchy_count - 1; i > 0; --i)
        ok += f.w.detach<child_of>(f.es[i]).has_value();
    madi::bench::do_not_optimize!(ok);
}

inline constexpr std::uint32_t likes_count = 65'536, likes_targets = 1024, likes_queries = 64;
struct Score {
    float points;
};
struct [[=reisa::relation{.exclusive = false}]] likes {};
using likes_world = reisa::world<reisa::schema<Score, likes>>;
// edges[2k], edges[2k + 1]: the two targets entity likes_targets + k likes.
inline std::span<const std::uint32_t> likes_edges() {
    static const std::vector<std::uint32_t> edges = [] {
        std::vector<std::uint32_t> v;
        for (std::uint32_t i = likes_targets; i < likes_count; ++i) {
            const std::uint32_t h = i * 2654435761u;
            const std::uint32_t a = (h >> 7) % likes_targets;
            std::uint32_t b = (h >> 19) % likes_targets;
            if (b == a)
                b = (b + 1) % likes_targets;
            v.push_back(a);
            v.push_back(b);
        }
        return v;
    }();
    return edges;
}
struct likes_fixture {
    likes_world w = std::move(*likes_world::open({.capacity = likes_count, .max_tables = 4}));
    std::vector<reisa::entity> es;
    likes_fixture() {
        es.reserve(likes_count);
        for (std::uint32_t i = 0; i < likes_count; ++i)
            es.push_back(*w.spawn(Score{static_cast<float>(i & 255)}));
        const auto edges = likes_edges();
        for (std::uint32_t k = 0; k < edges.size(); ++k)
            (void)w.attach<likes>(es[likes_targets + k / 2], es[edges[k]]);
        // Warm each measured endpoint before timing repeated lookups.
        for (std::uint32_t t = 0; t < likes_queries; ++t)
            (void)w.sources<likes>(es[t * (likes_targets / likes_queries)]);
    }
};
[[=madi::bench::Benchmark{"relation_query", "reisa"}, =madi::bench::throughput{.items = likes_queries},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void relation_query(likes_fixture &f) noexcept {
    float sum = 0;
    auto q = f.w.query<reisa::read<Score>>();
    for (std::uint32_t t = 0; t < likes_queries; ++t)
        (void)q.with_target<likes>(f.es[t * (likes_targets / likes_queries)], [&](const Score &s) { sum += s.points; });
    madi::bench::do_not_optimize!(sum);
}
}
