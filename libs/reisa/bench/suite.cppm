export module reisa_bench.suite;
import std;
import madi.bench;
import reisa;
import reisa_bench.iteration;

export namespace reisa_bench {
inline constexpr std::uint32_t spawn_count = 100'000;

struct [[=reisa::sparse_set{}]] SparseTransform {
    float x, y, z;
};
struct [[=reisa::sparse_set{}]] SparseVelocity {
    float vx, vy, vz;
};
using spawn_world = reisa::world<reisa::schema<Transform, Velocity>>;
using sparse_spawn_world = reisa::world<reisa::schema<SparseTransform, SparseVelocity>>;

template <class World> struct spawn_fixture {
    World w = std::move(*World::open({.capacity = 1u << 20, .max_tables = 8}));
    std::vector<reisa::entity> handles = std::vector<reisa::entity>(spawn_count);
};
struct clear_spawn_fixture : spawn_fixture<spawn_world> {};

[[=madi::bench::Benchmark{"spawn_100k", "reisa_table"}, =madi::bench::throughput{.items = spawn_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void spawn_table(spawn_fixture<spawn_world> &f) noexcept {
    std::uint64_t sum = 0;
    for (std::uint32_t i = 0; i < spawn_count; ++i) {
        f.handles[i] = *f.w.spawn(init_t(i), init_v(i));
        sum += f.handles[i].bits;
    }
    for (std::uint32_t i = 0; i < spawn_count; ++i)
        (void)f.w.destroy(f.handles[i]);
    madi::bench::do_not_optimize!(sum);
}

[[=madi::bench::Benchmark{"spawn_100k", "reisa_clear_spawn"}, =madi::bench::throughput{.items = spawn_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void spawn_clear(clear_spawn_fixture &f) noexcept {
    if (!f.w.clear()) std::terminate();
    std::uint64_t sum = 0;
    for (std::uint32_t i = 0; i < spawn_count; ++i)
        sum += f.w.spawn(init_t(i), init_v(i))->bits;
    madi::bench::do_not_optimize!(sum);
}

[[=madi::bench::Benchmark{"spawn_100k", "reisa_sparse"}, =madi::bench::throughput{.items = spawn_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void spawn_sparse(spawn_fixture<sparse_spawn_world> &f) noexcept {
    std::uint64_t sum = 0;
    for (std::uint32_t i = 0; i < spawn_count; ++i) {
        const Transform t = init_t(i);
        const Velocity v = init_v(i);
        f.handles[i] = *f.w.spawn(SparseTransform{t.x, t.y, t.z}, SparseVelocity{v.vx, v.vy, v.vz});
        sum += f.handles[i].bits;
    }
    for (std::uint32_t i = 0; i < spawn_count; ++i)
        (void)f.w.destroy(f.handles[i]);
    madi::bench::do_not_optimize!(sum);
}

template <reisa::layout L> inline float partial(iter_fixture<L> &f) noexcept {
    float first = 0;
    f.w.template each_chunk<reisa::write<Transform>>([&](auto t, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            t.x[i] += dt;
        first = t.x[0];
    });
    return first;
}
[[=madi::bench::Benchmark{"partial_iter", "reisa_soa"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void partial_soa(iter_fixture<reisa::layout::soa> &f) noexcept { madi::bench::do_not_optimize!(partial(f)); }
[[=madi::bench::Benchmark{"partial_iter", "reisa_aos"}, =madi::bench::relative{"partial_iter/reisa_soa"},
  =madi::bench::throughput{.items = iter_count}, =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void partial_aos(iter_fixture<reisa::layout::aos> &f) noexcept { madi::bench::do_not_optimize!(partial(f)); }
[[=madi::bench::Benchmark{"partial_iter", "reisa_aosoa"}, =madi::bench::relative{"partial_iter/reisa_soa"},
  =madi::bench::throughput{.items = iter_count}, =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void partial_aosoa(iter_fixture<reisa::layout::aosoa> &f) noexcept { madi::bench::do_not_optimize!(partial(f)); }

inline constexpr std::uint32_t rollback_count = 65'536;
using rollback_world = iter_world<reisa::layout::aos>;
struct rollback_fixture {
    rollback_world w = std::move(*rollback_world::open({.capacity = rollback_count, .max_tables = 4}));
    reisa::rollback_ring ring;
    rollback_fixture() {
        for (std::uint32_t i = 0; i < rollback_count; ++i)
            (void)w.spawn(init_t(i), init_v(i));
        ring = std::move(*reisa::rollback_ring::open({.slots = 16, .bytes_per_slot = reisa::state_size(w) * 2}));
        (void)ring.save(w, 0);
    }
};
[[=madi::bench::Benchmark{"rollback_8tick", "reisa"}, =madi::bench::throughput{.items = rollback_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void rollback_8tick(rollback_fixture &f) noexcept {
    (void)f.ring.restore(f.w, 0);
    for (std::uint64_t t = 1; t <= 8; ++t) {
        madi::bench::do_not_optimize!(integrate(f.w));
        f.w.advance();
        (void)f.ring.save(f.w, t);
    }
}
}
