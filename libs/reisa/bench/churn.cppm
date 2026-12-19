export module reisa_bench.churn;
import std;
import madi.bench;
import reisa;
import reisa_bench.iteration;

export namespace reisa_bench {
inline constexpr std::uint32_t churn_count = 100'000;

struct [[=reisa::sparse_set{}]] SparseDamage {
    float amount;
};
struct TableDamage {
    float amount;
};
struct Marked {};
struct [[=reisa::fragmenting{}]] FragMarked {};

using churn_world = reisa::world<reisa::schema<Transform, Velocity, SparseDamage, TableDamage, Marked, FragMarked>>;

struct churn_fixture {
    churn_world w = std::move(*churn_world::open({.capacity = churn_count, .max_tables = 16}));
    std::vector<reisa::entity> es;
    churn_fixture() {
        es.reserve(churn_count);
        for (std::uint32_t i = 0; i < churn_count; ++i)
            es.push_back(*w.spawn(init_t(i), init_v(i)));
    }
};

template <class C> inline std::uint32_t churn(churn_fixture &f, const C &value) noexcept {
    std::uint32_t ok = 0;
    for (reisa::entity e : f.es)
        ok += f.w.insert(e, value).has_value();
    for (reisa::entity e : f.es)
        ok += f.w.template remove<C>(e).has_value();
    return ok;
}

[[=madi::bench::Benchmark{"add_remove_churn", "reisa_sparse"}, =madi::bench::throughput{.items = churn_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void churn_sparse(churn_fixture &f) noexcept { madi::bench::do_not_optimize!(churn(f, SparseDamage{1})); }
[[=madi::bench::Benchmark{"add_remove_churn", "reisa_table"}, =madi::bench::throughput{.items = churn_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void churn_table(churn_fixture &f) noexcept { madi::bench::do_not_optimize!(churn(f, TableDamage{1})); }
[[=madi::bench::Benchmark{"tag_churn", "reisa_tag"}, =madi::bench::throughput{.items = churn_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void churn_tag(churn_fixture &f) noexcept { madi::bench::do_not_optimize!(churn(f, Marked{})); }
[[=madi::bench::Benchmark{"tag_churn", "reisa_fragmenting"}, =madi::bench::throughput{.items = churn_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void churn_fragmenting(churn_fixture &f) noexcept { madi::bench::do_not_optimize!(churn(f, FragMarked{})); }

// The default storage rule with the schema's systems listed: ChurnDamage carries no
// annotation, and the one listed system never names it, so inference makes it a sparse_set.
struct ChurnDamage {
    float amount;
};
template <class W> void integrate_churned(reisa::query<W, reisa::write<Transform>, reisa::read<Velocity>> q) {
    q.each_chunk([](auto t, auto v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            t.x[i] += v.vx[i];
    });
}
using listed_churn_world = reisa::world<reisa::schema<Transform, Velocity, ChurnDamage, reisa::systems<^^integrate_churned>>>;
static_assert(listed_churn_world::info_of<ChurnDamage>.storage == reisa::backend_kind::sparse_set);
struct listed_churn_fixture {
    listed_churn_world w = std::move(*listed_churn_world::open({.capacity = churn_count, .max_tables = 16}));
    std::vector<reisa::entity> es;
    listed_churn_fixture() {
        es.reserve(churn_count);
        for (std::uint32_t i = 0; i < churn_count; ++i)
            es.push_back(*w.spawn(init_t(i), init_v(i)));
    }
};
[[=madi::bench::Benchmark{"add_remove_churn", "reisa_default_systems"}, =madi::bench::throughput{.items = churn_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void churn_default_systems(listed_churn_fixture &f) noexcept {
    std::uint32_t ok = 0;
    for (reisa::entity e : f.es)
        ok += f.w.insert(e, ChurnDamage{1}).has_value();
    for (reisa::entity e : f.es)
        ok += f.w.remove<ChurnDamage>(e).has_value();
    madi::bench::do_not_optimize!(ok);
}
}
