export module reisa_bench.snapshot;
import std;
import madi.bench;
import reisa;
import reisa_bench.iteration;

export namespace reisa_bench {
inline constexpr std::uint32_t snapshot_count = 65'536;
using snapshot_world = iter_world<reisa::layout::aos>;

struct snapshot_fixture {
    snapshot_world a = std::move(*snapshot_world::open({.capacity = snapshot_count, .max_tables = 4}));
    std::vector<std::byte> image_a, image_b, image_work, delta;
    std::size_t size_a = 0, size_b = 0;
    snapshot_fixture() {
        std::vector<reisa::entity> es;
        for (std::uint32_t i = 0; i < snapshot_count; ++i) {
            const float f = static_cast<float>(i) * 0.01f;
            es.push_back(*a.spawn(Transform{f, f, f}, Velocity{1.0f, 2.0f, 3.0f}));
        }
        image_a.resize(reisa::state_size(a));
        size_a = *reisa::save_state(a, image_a);
        for (std::size_t i = 0; i < es.size(); i += 100)
            (void)a.patch<Transform>(es[i], [](Transform &t) { t.x += 0.25f; });
        image_b.resize(reisa::state_size(a));
        size_b = *reisa::save_state(a, image_b);
        for (std::size_t i = 0; i < es.size(); i += 100)
            (void)a.patch<Transform>(es[i], [](Transform &t) { t.x -= 0.25f; });
        image_work = image_a;
        delta.resize(reisa::max_delta_bytes(size_a, size_b));
    }
};

[[=madi::bench::Benchmark{"snapshot_64k", "reisa_hash"}, =madi::bench::throughput{.items = snapshot_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void snapshot_hash(snapshot_fixture &f) noexcept { madi::bench::do_not_optimize!(reisa::world_hash(f.a, 0xCAFEBABEULL).lo); }

[[=madi::bench::Benchmark{"snapshot_64k", "reisa_delta"}, =madi::bench::throughput{.items = snapshot_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void snapshot_delta(snapshot_fixture &f) noexcept {
    auto n = reisa::encode_delta(std::span{f.image_a}.first(f.size_a), std::span{f.image_b}.first(f.size_b), f.delta);
    if (n)
        (void)reisa::apply_delta(f.image_work, f.size_a, std::span{f.delta}.first(*n));
    madi::bench::do_not_optimize!(n);
}

[[=madi::bench::Benchmark{"snapshot_64k", "reisa_save"}, =madi::bench::throughput{.items = snapshot_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void snapshot_save(snapshot_fixture &f) noexcept { madi::bench::do_not_optimize!(reisa::save_state(f.a, f.image_work)); }

[[=madi::bench::Benchmark{"snapshot_64k", "reisa_restore"}, =madi::bench::throughput{.items = snapshot_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void snapshot_restore(snapshot_fixture &f) noexcept {
    madi::bench::do_not_optimize!(reisa::restore_state(f.a, std::span{f.image_a}.first(f.size_a)).has_value());
}
}
