export module reisa_bench.entities;
import std;
import madi.bench;
import reisa;

export namespace reisa_bench {
inline constexpr std::size_t entity_count = 100'000;

struct pool_fixture {
    reisa::entity_pool pool = std::move(*reisa::entity_pool::open({.capacity = 1u << 20}));
    std::vector<reisa::entity> handles = std::vector<reisa::entity>(entity_count);
};

[[=madi::bench::Benchmark{"create_destroy", "reisa"}, =madi::bench::throughput{.items = entity_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void create_destroy(pool_fixture &f) noexcept {
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < entity_count; ++i) {
        f.handles[i] = *f.pool.create();
        sum += f.handles[i].bits;
    }
    for (std::size_t i = 0; i < entity_count; ++i)
        (void)f.pool.destroy(f.handles[i]);
    madi::bench::do_not_optimize!(sum);
}

[[=madi::bench::Benchmark{"bulk_create_destroy", "reisa"}, =madi::bench::throughput{.items = entity_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void bulk_create_destroy(pool_fixture &f) noexcept {
    (void)f.pool.create_n(f.handles);
    std::uint64_t sum = 0;
    for (auto e : f.handles)
        sum += e.bits;
    madi::bench::do_not_optimize!(f.pool.destroy_n(f.handles));
    madi::bench::do_not_optimize!(sum);
}
}
