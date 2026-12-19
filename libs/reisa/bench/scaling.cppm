export module reisa_bench.scaling;
import std;
import madi.bench;
import reisa;

export namespace reisa_bench::scaling {
struct Body { unsigned x, y; };
template <int I> struct Data { unsigned value; };
template <int I> struct [[=reisa::sparse_set{}]] Sparse { unsigned value; };
template <int I> struct Flag {};
template <int I> struct [[=reisa::fragmenting{}]] Fragment {};

// Prepopulate all requested combinations. Flip a fifth modifier and then
// restore it, so every iteration starts with the same amount of work.
template <template <int> class M> struct modifiers {
    using World = reisa::world<reisa::schema<Body, M<0>, M<1>, M<2>, M<3>, M<4>, reisa::count_stats>>;
    static constexpr unsigned size = 16384;
    World w = std::move(*World::open({.capacity = size, .max_tables = 64}));
    explicit modifiers(unsigned combinations) {
        for (unsigned i = 0; i < size; ++i) {
            const auto e = *w.spawn(Body{i, 0});
            template for (constexpr int bit : std::array{0, 1, 2, 3})
                if (((i % combinations) & (1u << bit)) && !w.insert(e, M<bit>{})) std::terminate();
        }
    }
    void run(unsigned percent) noexcept {
        const unsigned changes = size * percent / 100;
        for (unsigned i = 0; i < changes; ++i)
            if (!w.insert(w.at(i), M<4>{})) std::terminate();
        unsigned sum = 0;
        w.template query<reisa::read<Body>, reisa::with<M<4>>>().each(
            [&](const Body &b) { sum += b.x; });
        if (sum != changes * (changes - 1) / 2) std::terminate();
        for (unsigned i = 0; i < changes; ++i)
            if (!w.template remove<M<4>>(w.at(i))) std::terminate();
        madi::bench::do_not_optimize!(sum);
    }
    std::size_t storage() const noexcept {
        std::size_t bytes = w.stats().table_bytes;
        template for (constexpr int bit : std::array{0, 1, 2, 3, 4})
            bytes += w.template backend_stats<M<bit>>().committed_bytes;
        return bytes;
    }
};
template <template <int> class M> inline void churn(unsigned combinations, unsigned percent) {
    static modifiers<M> two(2), sixteen(16);
    (combinations == 2 ? two : sixteen).run(percent);
}
inline constexpr auto sweep = madi::bench::cases{std::array{
    std::tuple{2u, 1u}, std::tuple{2u, 25u}, std::tuple{2u, 100u},
    std::tuple{16u, 1u}, std::tuple{16u, 25u}, std::tuple{16u, 100u}}};
[[=madi::bench::Benchmark{"scale", "table"}, =sweep]]
void table(unsigned combinations, unsigned pct) { churn<Data>(combinations, pct); }
[[=madi::bench::Benchmark{"scale", "sparse"}, =sweep]]
void sparse(unsigned combinations, unsigned pct) { churn<Sparse>(combinations, pct); }
[[=madi::bench::Benchmark{"scale", "bitset"}, =sweep]]
void bitset(unsigned combinations, unsigned pct) { churn<Flag>(combinations, pct); }
[[=madi::bench::Benchmark{"scale", "fragment"}, =sweep]]
void fragment(unsigned combinations, unsigned pct) { churn<Fragment>(combinations, pct); }

struct commands {
    using World = reisa::world<reisa::schema<Body, Data<0>>>;
    World w = std::move(*World::open({.capacity = 4096, .max_tables = 4}));
    reisa::command_set<World> set = std::move(*reisa::command_set<World>::open(
        {.bytes_per_worker = 1u << 20, .creates_per_worker = 4096}));
    unsigned run(unsigned count) noexcept {
        auto &b = set.buffer(0);
        b.begin(0, 0);
        for (unsigned i = 0; i < count; ++i) {
            auto child = b.spawn(Body{i, i});
            if (!child || !b.insert(*child, Data<0>{i}) || !b.destroy(*child)) std::terminate();
        }
        if (count == 4096 && b.spawn() != std::unexpected(reisa::error::queue_full)) std::terminate();
        const unsigned bytes = b.bytes_used();
        auto r = set.apply(w);
        if (!r || r->applied != 3 * count || r->failed || w.size()) std::terminate();
        return bytes;
    }
};
[[=madi::bench::Benchmark{"scale", "commands_256"}]]
void small(commands &c) { madi::bench::do_not_optimize!(c.run(256)); }
[[=madi::bench::Benchmark{"scale", "commands_capacity_4096"}]]
void full(commands &c) { madi::bench::do_not_optimize!(c.run(4096)); }

struct [[=reisa::relation{.exclusive = false, .max_edges = 8192}]] Link {};
struct graph {
    using World = reisa::world<reisa::schema<Link>>;
    World w = std::move(*World::open({.capacity = 4098, .max_tables = 2}));
    graph() {
        for (unsigned i = 0; i < 4098; ++i) if (!w.spawn()) std::terminate();
        for (unsigned i = 0; i < 4096; ++i)
            if (!w.attach<Link>(w.at(i), w.at(4096))) std::terminate();
    }
    void run(unsigned batch) noexcept {
        unsigned sum = 0;
        for (unsigned pass = 0; pass < 2; ++pass) {
            const auto from = w.at(4096 + pass), to = w.at(4097 - pass);
            for (unsigned i = 0; i < 64; ++i) {
                auto source = w.at(i);
                if (!w.detach<Link>(source, from) || !w.attach<Link>(source, to)) std::terminate();
                if ((i + 1) % batch == 0)
                    sum += w.sources<Link>(to).size() + w.targets<Link>(source).size();
            }
        }
        madi::bench::do_not_optimize!(sum);
    }
};
[[=madi::bench::Benchmark{"scale", "relationships_alternating"}]]
void alternating(graph &g) { g.run(1); }
[[=madi::bench::Benchmark{"scale", "relationships_batched"}]]
void batched(graph &g) { g.run(64); }

template <template <int> class M> bool audit(std::string_view name) {
    for (unsigned n : {2u, 16u}) {
        modifiers<M> f(n);
        f.run(100);
        auto result = madi::bench::count([&] { f.run(100); });
        const auto stats = f.w.template backend_stats<M<4>>();
        std::println("{} {} combinations, {} tables, {} B committed tables and modifiers, {} adds/removes per full pass",
                     name, n, f.w.stats().tables, f.storage(), stats.moves / 2);
        if (!result || result->allocations != 0) return false;
    }
    return true;
}
inline int footprint() {
    if (!audit<Data>("table") || !audit<Sparse>("sparse") || !audit<Flag>("bitset") || !audit<Fragment>("fragment"))
        return 1;
    commands c;
    graph g;
    std::println("4096 spawn/migrate/destroy triples, {} B records, 1 rejected creation", c.run(4096));
    std::println("4096 live edges, {} B saved world, 128 retargets per pass", reisa::state_size(g.w));
    auto a = madi::bench::count([&] { full(c); alternating(g); });
    if (!a || a->allocations) return 1;
    std::println("Steady-state allocations in modifier, command and relationship audits, 0");
    return 0;
}
}
